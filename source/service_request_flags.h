// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// service_request_flags.h -- ServiceRequest.flags.  Included by service_protocol.h.

#ifndef GREEN_CURVE_SERVICE_REQUEST_FLAGS_H
#define GREEN_CURVE_SERVICE_REQUEST_FLAGS_H

// ServiceRequest.flags bits. Bit 0 = interactive apply; on a state read it
// permits one explicit retry of an unavailable GPU backend. Bit 30 marks an
// "apply shared slot N" request (N in bits 8..15): under the shared-only policy
// the service ignores the client-supplied settings and applies its OWN copy of
// shared bank slot N, so a restricted user cannot smuggle custom OC.
#define SERVICE_REQUEST_FLAG_INTERACTIVE        0x00000001u
// Narrowly scoped Linux Reset flag: verify and release only the non-VF
// controls owned by a settled ACTIVE journal on a GPU without VF topology.
#define SERVICE_REQUEST_FLAG_RESET_OWNED_ONLY   0x00000002u
#define SERVICE_REQUEST_FLAG_FAN_RECOVERY       0x00000004u  // Apply only: a deliberately chosen fan setting
#define SERVICE_REQUEST_FLAG_SHARED_SLOT        0x40000000u
#define SERVICE_REQUEST_SHARED_SLOT_SHIFT  8
#define SERVICE_REQUEST_SHARED_SLOT_MASK   0xFFu

#endif  // GREEN_CURVE_SERVICE_REQUEST_FLAGS_H
