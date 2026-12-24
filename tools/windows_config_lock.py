# SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
# SPDX-License-Identifier: MIT
"""The app's Windows config transaction lock, for Windows tooling.

Same contract as source/config_storage_lock_win32.h: every process that is
not LocalSystem takes its own account's lock (a mutex in a private namespace
bound to the account's SID), and an elevated process also takes the machine
lock (a private namespace bound to Administrators), in that order. Each lock
object is refused unless its owner and every allow ACE are the boundary SID,
LocalSystem or Administrators; every wait is bounded.
"""

import ctypes
import itertools
import os
import struct
import threading
from contextlib import ExitStack, contextmanager

CONFIG_ACCOUNT_LOCK_BOUNDARY = "GreenCurve-ConfigAccount-v1"
CONFIG_MACHINE_LOCK_BOUNDARY = "GreenCurve-ConfigMachine-v1"
CONFIG_LOCK_LEAF = "ConfigLock"
CONFIG_ACCOUNT_LOCK_LABEL = "S:(ML;;NW;;;ME)"
CONFIG_MACHINE_LOCK_LABEL = "S:(ML;;NW;;;HI)"
CONFIG_MUTEX_ACCESS = 0x00120001  # SYNCHRONIZE | MUTEX_MODIFY_STATE | READ_CONTROL
# A plain named mutex for test fixtures that pass their own scratch name.
FIXTURE_MUTEX_SDDL = "D:P(A;;GA;;;OW)(A;;GA;;;SY)"

_WIN_LOCAL_SYSTEM_SID = 22
_WIN_BUILTIN_ADMINISTRATORS_SID = 26
_SE_KERNEL_OBJECT = 6
_OWNER_SECURITY_INFORMATION = 0x1
_DACL_SECURITY_INFORMATION = 0x4
_ERROR_ALREADY_EXISTS = 183
_ERROR_FILE_NOT_FOUND = 2
_ERROR_PATH_NOT_FOUND = 3
# A namespace alias is process-wide: each acquisition gets its own.
_ALIAS_COUNTER = itertools.count(1)


class SecurityAttributes(ctypes.Structure):
    _fields_ = [("length", ctypes.c_uint32),
                ("descriptor", ctypes.c_void_p), ("inherit", ctypes.c_int)]


def _apis():
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    security = ctypes.WinDLL("advapi32", use_last_error=True)
    vp, u32, wstr = ctypes.c_void_p, ctypes.c_uint32, ctypes.c_wchar_p
    for name, args, res in (
            ("CreateBoundaryDescriptorW", [wstr, u32], vp),
            ("AddSIDToBoundaryDescriptor", [ctypes.POINTER(vp), vp], ctypes.c_int),
            ("CreatePrivateNamespaceW", [ctypes.POINTER(SecurityAttributes), vp, wstr], vp),
            ("OpenPrivateNamespaceW", [vp, wstr], vp),
            ("ClosePrivateNamespace", [vp, u32], ctypes.c_ubyte),
            ("DeleteBoundaryDescriptor", [vp], None),
            ("CreateMutexExW", [ctypes.POINTER(SecurityAttributes), wstr, u32, u32], vp),
            ("WaitForSingleObject", [vp, u32], u32),
            ("ReleaseMutex", [vp], ctypes.c_int),
            ("CloseHandle", [vp], ctypes.c_int),
            ("LocalFree", [vp], vp),
            ("GetCurrentProcess", [], vp)):
        function = getattr(kernel, name)
        function.argtypes, function.restype = args, res
    for name, args, res in (
            ("ConvertStringSecurityDescriptorToSecurityDescriptorW",
             [wstr, u32, ctypes.POINTER(vp), vp], ctypes.c_int),
            ("GetSecurityDescriptorLength", [vp], u32),
            ("ConvertSidToStringSidW", [vp, ctypes.POINTER(wstr)], ctypes.c_int),
            ("CreateWellKnownSid", [u32, vp, vp, ctypes.POINTER(u32)], ctypes.c_int),
            ("CheckTokenMembership", [vp, vp, ctypes.POINTER(ctypes.c_int)], ctypes.c_int),
            ("OpenProcessToken", [vp, u32, ctypes.POINTER(vp)], ctypes.c_int),
            ("GetTokenInformation", [vp, u32, vp, u32, ctypes.POINTER(u32)], ctypes.c_int),
            ("GetSecurityInfo", [vp, u32, u32, ctypes.POINTER(vp), ctypes.POINTER(vp),
                                 ctypes.POINTER(vp), ctypes.POINTER(vp), ctypes.POINTER(vp)], u32)):
        function = getattr(security, name)
        function.argtypes, function.restype = args, res
    return kernel, security


def _well_known_sid(security, kind):
    buffer = ctypes.create_string_buffer(68)
    size = ctypes.c_uint32(len(buffer))
    if not security.CreateWellKnownSid(kind, None, buffer, ctypes.byref(size)):
        raise ctypes.WinError(ctypes.get_last_error())
    return buffer


def _process_user_sid(kernel, security):
    token = ctypes.c_void_p()
    if not security.OpenProcessToken(kernel.GetCurrentProcess(), 0x0008, ctypes.byref(token)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        buffer = ctypes.create_string_buffer(256)
        length = ctypes.c_uint32()
        if not security.GetTokenInformation(token, 1, buffer, len(buffer), ctypes.byref(length)):
            raise ctypes.WinError(ctypes.get_last_error())
        sid = ctypes.c_void_p.from_buffer(buffer).value  # TOKEN_USER.User.Sid
        copy = ctypes.create_string_buffer(68)
        ctypes.memmove(copy, sid, 68)
        return copy
    finally:
        kernel.CloseHandle(token)


def _sid_text(security, sid):
    text = ctypes.c_wchar_p()
    if not security.ConvertSidToStringSidW(sid, ctypes.byref(text)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return text.value
    finally:
        ctypes.WinDLL("kernel32").LocalFree(ctypes.cast(text, ctypes.c_void_p))


def sid_bytes(text):
    """The binary form of a numeric SID string (S-1-5-...)."""
    parts = text.split("-")
    if len(parts) < 4 or parts[0] != "S":
        raise ValueError("a numeric SID string is required")
    subs = [int(part) for part in parts[3:]]
    return struct.pack("<BB", int(parts[1]), len(subs)) + \
        int(parts[2]).to_bytes(6, "big") + struct.pack(f"<{len(subs)}I", *subs)


_TRUSTED_SIDS = (sid_bytes("S-1-5-18"), sid_bytes("S-1-5-32-544"))
_SE_DACL_PRESENT = 0x0004
_SE_SELF_RELATIVE = 0x8000


def _sid_at(raw, offset, end):
    """The SID stored at `offset`, or None when it does not fit before `end`."""
    if offset + 8 > end or raw[offset] != 1:
        return None
    length = 8 + 4 * raw[offset + 1]
    return raw[offset:offset + length] if offset + length <= end else None


def descriptor_is_trusted(raw, boundary_sid):
    """The trust rule of service_private_lock_descriptor_is_trusted().

    `raw` is a self-relative security descriptor and `boundary_sid` a binary
    SID. SIDs are compared as bytes, never as SDDL text: Windows prints some
    accounts as an alias instead of the numeric SID.
    """
    trusted = (*_TRUSTED_SIDS, bytes(boundary_sid))
    if len(raw) < 20:
        return False
    _revision, _, control, owner, _group, _sacl, dacl = struct.unpack_from("<BBHIIII", raw)
    if not control & _SE_SELF_RELATIVE or not owner or \
            _sid_at(raw, owner, len(raw)) not in trusted:
        return False
    if not control & _SE_DACL_PRESENT or not dacl or dacl + 8 > len(raw):
        return False
    _, _, acl_size, ace_count, _ = struct.unpack_from("<BBHHH", raw, dacl)
    end = dacl + acl_size
    if end > len(raw):
        return False
    at = dacl + 8
    for _ in range(ace_count):
        if at + 8 > end:
            return False
        ace_type, _, ace_size = struct.unpack_from("<BBH", raw, at)
        if ace_size < 8 or at + ace_size > end:
            return False
        if ace_type != 1:  # ACCESS_DENIED_ACE_TYPE only narrows access
            if ace_type != 0 or _sid_at(raw, at + 8, at + ace_size) not in trusted:
                return False
        at += ace_size
    return True


def _descriptor_bytes(security, descriptor):
    return ctypes.string_at(descriptor, security.GetSecurityDescriptorLength(descriptor))


@contextmanager
def _namespace_lock(kernel, security, boundary_name, alias, boundary_sid, label, timeout_ms):
    system = _well_known_sid(security, _WIN_LOCAL_SYSTEM_SID)
    boundary_text = _sid_text(security, boundary_sid)
    sddl = f"D:P(A;;GA;;;{boundary_text})(A;;GA;;;{_sid_text(security, system)}){label}"
    descriptor = ctypes.c_void_p()
    if not security.ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, 1, ctypes.byref(descriptor), None):
        raise ctypes.WinError(ctypes.get_last_error())
    boundary = ctypes.c_void_p(kernel.CreateBoundaryDescriptorW(boundary_name, 0))
    namespace = None
    mutex = None
    acquired = False
    try:
        if not boundary.value or not kernel.AddSIDToBoundaryDescriptor(
                ctypes.byref(boundary), ctypes.cast(boundary_sid, ctypes.c_void_p)):
            raise OSError(ctypes.get_last_error(), "Configuration lock boundary setup failed")
        attributes = SecurityAttributes(ctypes.sizeof(SecurityAttributes), descriptor, False)
        for _attempt in range(4):
            namespace = kernel.CreatePrivateNamespaceW(ctypes.byref(attributes), boundary, alias)
            if namespace:
                break
            error = ctypes.get_last_error()
            if error != _ERROR_ALREADY_EXISTS:
                raise OSError(error, f"Configuration lock namespace {boundary_name} refused")
            namespace = kernel.OpenPrivateNamespaceW(boundary, alias)
            if namespace:
                break
            error = ctypes.get_last_error()
            if error not in (_ERROR_FILE_NOT_FOUND, _ERROR_PATH_NOT_FOUND):
                raise OSError(error, f"Configuration lock namespace {boundary_name} not opened")
        if not namespace:
            raise OSError(_ERROR_PATH_NOT_FOUND, "Configuration lock namespace kept vanishing")
        mutex = kernel.CreateMutexExW(ctypes.byref(attributes), f"{alias}\\{CONFIG_LOCK_LEAF}",
                                      0, CONFIG_MUTEX_ACCESS)
        if not mutex:
            raise OSError(ctypes.get_last_error(), "Configuration lock creation/open failed")
        current = ctypes.c_void_p()
        if security.GetSecurityInfo(mutex, _SE_KERNEL_OBJECT,
                                    _OWNER_SECURITY_INFORMATION | _DACL_SECURITY_INFORMATION,
                                    None, None, None, None, ctypes.byref(current)) != 0:
            raise OSError(ctypes.get_last_error(), "Configuration lock security unreadable")
        try:
            trusted = descriptor_is_trusted(_descriptor_bytes(security, current),
                                            sid_bytes(boundary_text))
        finally:
            kernel.LocalFree(current)
        if not trusted:
            raise PermissionError("Configuration lock names another account; refusing to wait on it")
        result = kernel.WaitForSingleObject(mutex, timeout_ms)
        if result == 258:  # WAIT_TIMEOUT
            raise TimeoutError("Configuration lock wait timed out; no settings were changed")
        if result not in (0, 0x80):  # WAIT_OBJECT_0 / WAIT_ABANDONED
            raise OSError(ctypes.get_last_error(), "Configuration lock wait failed")
        acquired = True
        yield
    finally:
        try:
            if acquired and not kernel.ReleaseMutex(mutex):
                raise OSError(ctypes.get_last_error(), "Configuration lock release failed")
        finally:
            if mutex:
                kernel.CloseHandle(mutex)
            if namespace:
                kernel.ClosePrivateNamespace(namespace, 0)
            if boundary.value:
                kernel.DeleteBoundaryDescriptor(boundary)
            kernel.LocalFree(descriptor)


@contextmanager
def _fixture_lock(kernel, security, name, timeout_ms):
    descriptor = ctypes.c_void_p()
    if not security.ConvertStringSecurityDescriptorToSecurityDescriptorW(
            FIXTURE_MUTEX_SDDL, 1, ctypes.byref(descriptor), None):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        attributes = SecurityAttributes(ctypes.sizeof(SecurityAttributes), descriptor, False)
        mutex = kernel.CreateMutexExW(ctypes.byref(attributes), name, 0, CONFIG_MUTEX_ACCESS)
        error = ctypes.get_last_error()
    finally:
        kernel.LocalFree(descriptor)
    if not mutex:
        raise OSError(error, "Configuration mutex creation/open failed")
    acquired = False
    try:
        result = kernel.WaitForSingleObject(mutex, timeout_ms)
        if result == 258:
            raise TimeoutError("Configuration mutex wait timed out; no settings were changed")
        if result not in (0, 0x80):
            raise OSError(ctypes.get_last_error(), "Configuration mutex wait failed")
        acquired = True
        yield
    finally:
        try:
            if acquired and not kernel.ReleaseMutex(mutex):
                raise OSError(ctypes.get_last_error(), "Configuration mutex release failed")
        finally:
            kernel.CloseHandle(mutex)


@contextmanager
def config_storage_lock(name=None, timeout_ms=5000):
    """Hold the app's config locks, or fail before any configuration read or write.

    `name` is for test fixtures: a scratch mutex of that name instead of the
    app's locks. Non-Windows tests inject a lock for byte-edit fixtures; a real
    Windows machine configuration must never be edited under an unrelated
    host lock.
    """
    # Arguments before the platform, so a wrong call fails the same everywhere.
    if timeout_ms is None or timeout_ms < 0 or timeout_ms >= 0xFFFFFFFF:
        raise ValueError("configuration lock waits are bounded")
    if os.name != "nt":
        raise RuntimeError("Windows configuration storage requires its native locks")
    kernel, security = _apis()
    if name is not None:
        with _fixture_lock(kernel, security, name, timeout_ms):
            yield
        return
    account = _process_user_sid(kernel, security)
    admins = _well_known_sid(security, _WIN_BUILTIN_ADMINISTRATORS_SID)
    elevated = ctypes.c_int(0)
    if not security.CheckTokenMembership(None, admins, ctypes.byref(elevated)):
        raise ctypes.WinError(ctypes.get_last_error())
    suffix = f"{os.getpid()}-{threading.get_ident()}-{next(_ALIAS_COUNTER)}"
    with ExitStack() as stack:
        stack.enter_context(_namespace_lock(
            kernel, security, CONFIG_ACCOUNT_LOCK_BOUNDARY, f"GcToolConfigAccount{suffix}",
            account, CONFIG_ACCOUNT_LOCK_LABEL, timeout_ms))
        if elevated.value:
            stack.enter_context(_namespace_lock(
                kernel, security, CONFIG_MACHINE_LOCK_BOUNDARY, f"GcToolConfigMachine{suffix}",
                admins, CONFIG_MACHINE_LOCK_LABEL, timeout_ms))
        yield
