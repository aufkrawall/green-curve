// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Hardware-free tests include production transition helpers and rollback.
// Fake dependencies below record driver effects; no GPU libraries are loaded.

#include <cstdio>
#include <cstdlib>
#include <climits>
#include <cassert>
#include <cstring>
#include <algorithm>
#include <cstdarg>
#include "desired_authoring_types.h"
#include "graphics_scalar_recovery.h"
namespace clock_transition_fixture {
constexpr int VF_NUM_POINTS=128, MAX_GPU_FANS=4;
using gc_u32=unsigned int;
enum LockMode:int {LOCK_MODE_NONE=0,LOCK_MODE_FLATTEN=1,LOCK_MODE_HARD=2};
enum GpuFamily:int {GPU_FAMILY_UNKNOWN=0,GPU_FAMILY_PASCAL=1,GPU_FAMILY_TURING=2};
using nvmlReturn_t=int;
enum {NVML_SUCCESS=0,NVML_ERROR_NOT_SUPPORTED=3,NVML_ERROR_UNKNOWN=999,
      NVML_CLOCK_GRAPHICS=0,NVML_CLOCK_SM=1,NVML_CLOCK_MEM=2,
      NVML_CLOCK_ID_CURRENT=0,NVML_TEMPERATURE_GPU=0,
      NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW=0,
      XBAR_PINNED_SYS_ENTRY_INDEX=1,XBAR_PINNED_VIDEO_ENTRY_INDEX=2};
struct Point {unsigned int freq_kHz,volt_uV;};
struct DesiredSettings {
 bool hasLock{},resetOcBeforeApply{},hasGpuOffset{},hasPowerLimit{},hasMemOffset{};
 LockMode lockMode{}; unsigned int lockMHz{}; int lockCi{},gpuOffsetMHz{},gpuOffsetExcludeLowCount{};
 bool hasXbarOffsetKhz{},hasXbarMsvddOffsetUv{},hasSysClkOffsetKhz{},hasVideoClkOffsetKhz{};
 bool hasCurvePoint[VF_NUM_POINTS]{};
 unsigned int curvePointMHz[VF_NUM_POINTS]{};
 bool curvePointFromGpuOffset[VF_NUM_POINTS]{};
 unsigned char curvePointCaptured[VF_NUM_POINTS]{};
 long long curvePointCapturedOffsetHz[VF_NUM_POINTS]{};
 ::DesiredAuthoringFields authoring{};
};
static bool service_request_replaces_lock_domain(const DesiredSettings* d) {
 return d->hasLock||d->hasGpuOffset||d->resetOcBeforeApply;
}
static void lb_log(const char*,...){}
static void debug_log(const char*,...){}
static void set_last_apply_phase(const char*){}
struct nvmlUtilization_t {unsigned int gpu,memory;};
struct Api {
 int (*setGpuLockedClocks)(int,unsigned int,unsigned int){};
 int (*resetGpuLockedClocks)(int){};
 int (*getClock)(int,int,int,unsigned int*){};
 int (*getTemperature)(int,int,unsigned int*){};
 int (*getUtilization)(int,nvmlUtilization_t*){};
 int (*getPowerUsage)(int,unsigned int*){};
 int (*setPowerLimit)(int,unsigned int){};
 int (*setDefaultFanSpeed)(int,unsigned int){};
 int (*setFanControlPolicy)(int,unsigned int,unsigned int){};
 int (*setFanSpeed)(int,unsigned int,unsigned int){};
 int (*getFanControlPolicy)(int,unsigned int,unsigned int*){};
 int (*getNumFans)(int,unsigned int*){};
};
struct LinuxGpuState {
 GraphicsScalarRecoveryState graphicsRecovery{};
 unsigned int retainedTransitionCeilingMHz{};
 GpuFamily family{};
 Api nvml{}; int nvmlDevice{}; Point curve[VF_NUM_POINTS]{};
 unsigned char vfMask[32]{0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
                          0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
 int freqOffsets[VF_NUM_POINTS]{};
 gc_i64 freqOffsetsHz[VF_NUM_POINTS]{};
 bool vfOffsetsHzValid{};
 int powerLimitCurrentmW{},powerLimitDefaultmW{};
 unsigned int ownedFanCount{};
 gc_u32 memoryControlSurfaces{};
 gc_u32 memoryAttemptedSurfaces{};
 bool writeIdentityResolved = true;
};
static unsigned int cap=0, resets=0, armCalls=0;
static bool refuseReset=false;
static bool refuseArm=false;
// Which refusal the fake driver gives back. 1 is a generic error (a clamp this
// GPU can hold, declined this time); NVML_ERROR_NOT_SUPPORTED is a GPU that has
// no locked-clock control at all, which the two cases must not be confused.
static int armRefusalCode=1;
static int setCap(int,unsigned int,unsigned int hi){++armCalls;if(refuseArm)return armRefusalCode;cap=hi;return 0;}
static int resetRefusalCode=NVML_ERROR_NOT_SUPPORTED;
static int resetCap(int){++resets;if(refuseReset)return resetRefusalCode;cap=0;return 0;}
enum ServiceMutationDomain : gc_u32 {
    SERVICE_MUTATION_DOMAIN_RESET_BASELINE = 1u << 0,
    SERVICE_MUTATION_DOMAIN_GPU_OFFSET = 1u << 1,
    SERVICE_MUTATION_DOMAIN_MEM_OFFSET = 1u << 2,
    SERVICE_MUTATION_DOMAIN_POWER = 1u << 3,
    SERVICE_MUTATION_DOMAIN_VF_CURVE = 1u << 4,
    SERVICE_MUTATION_DOMAIN_LOCK = 1u << 5,
    SERVICE_MUTATION_DOMAIN_FAN = 1u << 6,
    SERVICE_MUTATION_DOMAIN_XBAR = 1u << 7,
    SERVICE_MUTATION_DOMAIN_SYS_CLK = 1u << 8,
    SERVICE_MUTATION_DOMAIN_VIDEO_CLK = 1u << 9,
};
struct LinuxHardwareSnapshot {
    GraphicsScalarPreimage graphicsPreimage{};
    bool valid;
    gc_u32 availableMutationDomains;
    bool gpuOffsetValid;
    bool memOffsetValid;
    bool powerValid;
    bool curveValid;
    bool fanValid;
    bool xbarValid;
    bool sysClkValid;
    bool videoClkValid;
    int gpuOffsetMHz;
    bool gpuOffsetExact;
    unsigned int gpuOffsetSurface;
    // Display/actual MHz (NVML effective MHz halved at capture, as on Windows).
    int memOffsetMHz;
    bool memOffsetExact;
    unsigned int memOffsetSurface;
    int memOffsetEffectiveMHz;
    struct { unsigned int validMask; } resetMemory;
    gc_u32 memoryControlSurfaces;
    unsigned int powerLimitmW;
    int xbarOffsetKhz;
    int xbarMsvddOffsetUv;
    int sysClkOffsetKhz;
    int videoClkOffsetKhz;
    int curveOffsets[VF_NUM_POINTS];
    long long curveOffsetsHz[VF_NUM_POINTS];
    bool curveOffsetsExact;
    bool curveMask[VF_NUM_POINTS];
    bool curvePopulated[VF_NUM_POINTS];
    unsigned int curveVoltages[VF_NUM_POINTS];
    bool curveTopologyCaptured;
    unsigned int fanCount;
    unsigned int fanPolicy[MAX_GPU_FANS];
    // The *intended* duty per fan, not the measured one.  Rollback has to
    // restore what the driver was told to hold; restoring a measured 0% from a
    // stopped fan would strand the GPU at a duty nobody asked for.
    unsigned int fanTargetPercent[MAX_GPU_FANS];
    bool fanTargetKnown[MAX_GPU_FANS];
};

#include "apply_clock_ceiling_policy.h"
#include "linux_transaction.h"
#include "linux_apply_ceiling.h"
static int clockOffsetWrites=0, curveOffsetWrites=0, memoryOffsetWrites=0;
static int lastMemoryOffsetMHz=0;
static unsigned int lastMemoryOffsetSurface=0;
static int lastGraphicsOffsetMHz=0;
static unsigned int lastGraphicsOffsetSurface=0;
static long long lastCurveOffsetHz=0;
static bool lastCurveExact=false;
static bool curveRestoreClobbersGraphics=false;
static bool nvml_set_clock_offset(LinuxGpuState*,unsigned int domain,int value,unsigned int surface=0){
 ++clockOffsetWrites;if(domain==NVML_CLOCK_MEM){++memoryOffsetWrites;lastMemoryOffsetMHz=value;lastMemoryOffsetSurface=surface;}
 if(domain==NVML_CLOCK_GRAPHICS){lastGraphicsOffsetMHz=value;lastGraphicsOffsetSurface=surface;}return true;
}
static int nvml_mem_effective_mhz_from_display_mhz(int x){return x*2;}
static bool linux_named_graphics_matches(LinuxGpuState*, gc_u32 surface, int expected) {
 return lastGraphicsOffsetSurface==surface&&lastGraphicsOffsetMHz==expected;
}
template<class... A> static bool linux_xbar_write_owned(A...){return true;}
template<class... A> static bool linux_xbar_write_entry(A...){return true;}
template<class... A> static bool linux_read_power_limit_pair(A...){return true;}
template<class... A> static bool nvml_read_fan_intent(A...){return true;}
template<class... A> static int nvml_read_fan_measured(A...){return 0;}
template<class... A> static bool fan_manual_write_confirmed(A...){return true;}
static void gc_strlcpy(char* dst,size_t n,const char* s){if(dst&&n)std::snprintf(dst,n,"%s",s);}
static void linux_backend_refresh(LinuxGpuState*){}
static bool apply_curve_offsets_verified(LinuxGpuState*,const int*,const bool*,int,
 const long long* hz=nullptr,const bool* exact=nullptr){
 ++curveOffsetWrites;lastCurveExact=hz&&exact&&exact[0];
 if(curveRestoreClobbersGraphics)++lastGraphicsOffsetMHz;
 lastCurveOffsetHz=lastCurveExact?hz[0]:0;return true;
}
template<class T> static bool linux_write_reset_memory(LinuxGpuState*, T) { return false; }
template<class T> static bool linux_reset_memory_matches(LinuxGpuState*, T) { return false; }
static bool linux_backend_confirm_write_identity(LinuxGpuState* g, char*, size_t) { return g && g->writeIdentityResolved; }
static bool linux_rollback_refresh_vf(LinuxGpuState*) { return true; }
struct NvmlClockOffsetReadback { bool offsetValid; int offsetMHz; };
static NvmlClockOffsetReadback nvml_read_clock_offset(LinuxGpuState*, unsigned int) { return {}; }
struct FixtureExactRead { bool valid; int value; };
template<class... A> static FixtureExactRead nvml_exact_clock_read(A...) { return {}; }
#include "linux_backend_rollback.h"
static bool linux_apply_reset_baseline_vf_curve(LinuxGpuState*) {++curveOffsetWrites;return true;}
static bool linux_write_named_graphics(LinuxGpuState* g, gc_u32 surface, int value) {
 return nvml_set_clock_offset(g, NVML_CLOCK_GRAPHICS, value, surface);
}
#include "linux_apply_baseline.h"
struct ProbeContext {LinuxGpuState* gpu; DesiredSettings* d; LinuxHardwareSnapshot* s; LinuxApplyCeilingTransaction* tx;};
static bool probeStep(void* raw,unsigned int phase){
 auto* p=(ProbeContext*)raw;
 if(phase!=LINUX_MUTATION_LOCK_CEILING)return false;
 return linux_apply_arm_transition_ceiling(p->gpu,*p->tx,p->d,p->d);
}
static bool probeRollback(void* raw,unsigned int phases){
 auto* p=(ProbeContext*)raw; char err[128]{};
 return linux_backend_restore_snapshot(p->gpu,*p->tx,p->s,phases,err,sizeof(err));
}
#include "vf_offset_range_policy.h"
static VfOffsetRange vf_offset_range_current(){return vf_offset_range_fallback();}
static int clamp_freq_delta_khz(int x){return std::clamp(x,-1000000,1000000);}
static int gpu_offset_component_mhz_for_point(int ci,int offset,int excluded){return ci<excluded?0:offset;}
#include "gpu_backend_apply_targets.h"

using VFCurvePoint = Point;
using DWORD = unsigned long;
struct App {
 bool isServiceProcess=true,usingBackgroundService=false,loaded=false;
 int numVisible=0,numPopulated=0;
 Point curve[VF_NUM_POINTS]{}; int freqOffsets[VF_NUM_POINTS]{};
 long long freqOffsetsHz[VF_NUM_POINTS]{}; bool vfOffsetsHzValid{};
 long long curveFrequencyHz[VF_NUM_POINTS]{}; bool vfFrequenciesHzValid{};
 int gpuClockOffsetkHz{}; LockMode lockMode{},appliedLockMode{};
 int lockedVi=-1,lockedCi=-1,appliedLockVi=-1,appliedLockCi=-1; bool guiLockTracksAnchor=true;
 GpuFamily gpuFamily{};
 unsigned int appliedLockFreq{},lockedFreq{},transitionClockCapMHz{}; bool transitionClockCapActive{};
 int readback{}; bool powerLimitWriteUncertain{},memOffsetWriteUncertain{};
 unsigned int gpuOffsetOwnedSurface{},gpuOffsetUncertainSurface{};
 unsigned int gpuOffsetRecoverySurfaces{};
};
static App g_app;
static Api g_nvml_api;
static bool nvml_ensure_ready(){return true;}
static bool nvml_set_gpu_locked_clocks(unsigned int lo,unsigned int hi,char*,size_t,
                                       bool* notSupportedOut=nullptr){
 int rc=setCap(0,lo,hi);
 if(notSupportedOut)*notSupportedOut=(rc==NVML_ERROR_NOT_SUPPORTED);
 return rc==0;}
static bool nvml_reset_gpu_locked_clocks(char*,size_t,bool* notSupportedOut=nullptr){
 const int rc=resetCap(0);if(notSupportedOut)*notSupportedOut=rc==NVML_ERROR_NOT_SUPPORTED;return rc==0;}
static const char* lock_mode_name(LockMode){return "fixture";}
static unsigned int displayed_curve_mhz(unsigned int khz){return khz/1000;}
static unsigned int curve_point_verify_tolerance_mhz(int){return 8;}
static void set_message(char* dst,size_t size,const char* format,...){
 va_list ap;va_start(ap,format);std::vsnprintf(dst,size,format,ap);va_end(ap);
}
static void set_curve_target_mismatch_detail(int,unsigned int,unsigned int,bool,const int*,char* dst,size_t size){
 std::snprintf(dst,size,"mismatch");
}
static void apply_clock_witness_set_clamp(unsigned int,bool){}
static void apply_clock_witness_finish_transition(){}
static void apply_clock_witness_record_at_arming(const char*){}
#include "gpu_backend_apply_ceiling.h"
#include "gpu_backend_apply_verify.h"
#include "clock_reset_policy.h"
struct ServiceResponse {struct {bool loaded;} snapshot;};
static bool service_client_get_ready_state(ServiceResponse*,int,const char*,char*,size_t){return false;}
static void apply_ready_service_envelope_to_app(ServiceResponse*){}
static void Sleep(DWORD){}
static void apply_clock_witness_poll(const char*){}
struct Sample {bool curveOk,offsetsOk;unsigned int freq;};
static Sample samples[3]{};
static int sampleIndex=0;
static bool nvapi_read_curve(){
 const auto sample=samples[sampleIndex];
 g_app.vfFrequenciesHzValid=sample.curveOk&&sample.freq>0;
 if(sample.curveOk)g_app.curveFrequencyHz[0]=(long long)sample.freq*1000+500;
 if(sample.curveOk){g_app.curve[0].freq_kHz=sample.freq;g_app.numPopulated=sample.freq?1:0;}
 return sample.curveOk;
}
static bool nvapi_read_offsets(){
 const auto sample=samples[sampleIndex++];
 g_app.vfOffsetsHzValid=sample.offsetsOk;
 if(sample.offsetsOk)g_app.freqOffsetsHz[0]=(long long)(sample.freq/1000)*1000+500;
 if(sample.offsetsOk)g_app.freqOffsets[0]=(int)(sample.freq/1000);
 return sample.offsetsOk;
}
static void rebuild_visible_map(){g_app.numVisible=g_app.numPopulated;}
static void detect_locked_tail_from_curve(){}
#include "gpu_backend_snapshot.h"

static bool failScalar=false,failCurve=false;
static int scalarWrites=0,curveWrites=0;
static ApplyRecoveryResult rollback_to_safe_defaults(){
 auto r=reset_core_clock_controls(false,true,
   [](){++scalarWrites;return !failScalar;},
   [](){++curveWrites;return !failCurve;}, [](){return true;});
 if(apply_recovery_permits_release(r)){resetCap(0);r.restrictionReleased=true;}
 return r;
}
#define ARRAY_COUNT(x) (sizeof(x)/sizeof((x)[0]))
static void StringCchCopyA(char* dst,size_t n,const char* s){std::snprintf(dst,n,"%s",s);}
static void invalidate_scalar_readbacks(int*){}
static void refresh_global_state(char*,size_t){}
#include "gpu_backend_apply_failure.h"
#undef ARRAY_COUNT
#define CHECK(condition) do { if(!(condition)){std::fprintf(stderr,"clock transition check failed at %d: %s\n",__LINE__,#condition);return __LINE__;} } while(0)
#include "modeled_transition_backend_cases.h"
#include "linux_ceiling_transaction_cases.h"

static int run(){
 // One explicit F-APPLY-CEILING transaction per scenario; `tx = {}` starts the next.
 LinuxApplyCeilingTransaction tx = {};
 CHECK(apply_clock_requires_unavailable_scalar_guard(true,true,true,150,0,true,150000));
 CHECK(apply_clock_requires_unavailable_scalar_guard(true,true,true,150,0,false,0));
 CHECK(apply_clock_requires_unavailable_scalar_guard(true,true,true,-100,0,true,0));
 CHECK(!apply_clock_requires_unavailable_scalar_guard(true,true,true,150,0,false,150000));
 CHECK(!apply_clock_requires_unavailable_scalar_guard(true,true,true,150,1,true,0));
 CHECK(!apply_clock_requires_unavailable_scalar_guard(true,true,true,0,0,true,0));
 CHECK(!apply_clock_requires_unavailable_scalar_guard(true,true,false,150,0,true,0));
 CHECK(!apply_clock_requires_unavailable_scalar_guard(true,false,true,150,0,true,0));
 CHECK(!apply_clock_requires_unavailable_scalar_guard(false,true,true,150,0,true,0));
 {
   DesiredSettings request{}; request.hasGpuOffset=true; request.gpuOffsetMHz=150;
   g_app.gpuFamily=GPU_FAMILY_PASCAL; char message[384]{};
   CHECK(!apply_clock_scalar_transition_precheck(&request,true,message,sizeof(message)));
   CHECK(std::strstr(message,"Nothing was changed") && scalarWrites==0 && curveWrites==0);
   CHECK(apply_clock_scalar_transition_precheck(&request,false,message,sizeof(message)));
   g_app={};
 }
 LinuxGpuState g{};g.nvml.setGpuLockedClocks=setCap;g.nvml.resetGpuLockedClocks=resetCap;
 g.curve[0].freq_kHz=3600000;
 DesiredSettings old{},next{};old.hasLock=next.hasLock=true;
 old.lockMode=next.lockMode=LOCK_MODE_HARD;old.lockMHz=2500;next.lockMHz=3000;next.resetOcBeforeApply=true;
 LinuxHardwareSnapshot snapshot{};snapshot.valid=snapshot.curveValid=true;
 // Real arm + final-lock calls, both directions and every mode pair, repeated.
 for(int repeat=0;repeat<3;++repeat)for(int from=0;from<3;++from)for(int to=0;to<3;++to){
   old.lockMode=(LockMode)from;old.lockMHz=repeat==1?3000:2500;
   next.lockMode=(LockMode)to;next.lockMHz=repeat==1?2500:3000;
   next.hasLock=to!=0;g.freqOffsets[0]=from==0?-200000:0;
   tx = {};linux_apply_ceiling_note_outgoing(tx,&old);
   tx.outgoingCeilingMHz=linux_outgoing_ceiling_mhz(&g,&old);
   auto planned=linux_apply_clock_ceiling_plan(&g,tx,&next,&old);
   CHECK(planned.required);CHECK(linux_apply_arm_transition_ceiling(&g,tx,&next,&old));
   CHECK(cap==planned.ceilingMHz);
   if(from==LOCK_MODE_HARD)CHECK(cap<=old.lockMHz);
   CHECK(linux_snapshot_curve_needs_a_pin(tx,&snapshot)==(from==LOCK_MODE_HARD));
   CHECK(linux_apply_reset_baseline_locked_clocks(&g,tx,&next));CHECK(cap==planned.ceilingMHz);
   CHECK(linux_apply_write_final_lock(&g,tx,&next));
   CHECK(cap==(to==LOCK_MODE_HARD?next.lockMHz:0));
 }
 old.lockMode=next.lockMode=LOCK_MODE_HARD;old.lockMHz=2500;next.lockMHz=3000;next.hasLock=true;
 // A VRAM-only edit requires maximum-only protection while preserving a
 // flattened curve. A driver that accepts fixed clocks only is insufficient.
 {
   DesiredSettings flattened = old, memory{};
   flattened.lockMode = LOCK_MODE_FLATTEN;
   memory.hasMemOffset = true;
   tx = {};
   auto plan = linux_apply_clock_ceiling_plan(&g,tx,&memory, &flattened);
   CHECK(plan.required && plan.arm && !plan.symmetricFallbackAllowed &&
         plan.reason == APPLY_CEILING_REASON_MEMORY_DROPS_FLATTEN);
   auto fixedOnly = [](int, unsigned int low, unsigned int high) -> int {
       ++armCalls;
       if (low == 0 || low != high) return NVML_ERROR_NOT_SUPPORTED;
       cap = high;
       return NVML_SUCCESS;
   };
   g.nvml.setGpuLockedClocks = fixedOnly;
   cap = 0;
   const unsigned int calls = armCalls;
   CHECK(!linux_apply_arm_transition_ceiling(&g,tx,&memory, &flattened));
   CHECK(cap == 0 && armCalls == calls + 1);
   DesiredSettings cold = flattened;
   cold.resetOcBeforeApply = true;
   tx = {};
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&cold, nullptr));
   CHECK(!tx.armed && !tx.plan.symmetricFallbackAllowed &&
         cap == 0 && armCalls == calls + 2);
   g.nvml.setGpuLockedClocks = setCap;

   g_app.curve[0].freq_kHz = 2500000;
   g_nvml_api.setGpuLockedClocks = setCap;
   g_nvml_api.resetGpuLockedClocks = resetCap;
   ApplyClockCeilingGuard memoryGuard(&memory, false, false, nullptr, true);
   CHECK(memoryGuard.plan.required && memoryGuard.plan.ceilingMHz == 2500 &&
         !memoryGuard.plan.symmetricFallbackAllowed &&
         memoryGuard.plan.reason == APPLY_CEILING_REASON_MEMORY_DROPS_FLATTEN);

   // Full resetting profile switches away from FLATTEN with hasMemOffset=true:
   // Pascal (NOT_SUPPORTED on every clamp form) keeps its exemption for
   // FLATTEN->FLATTEN and FLATTEN->stock switches, and FLATTEN->HARD retains
   // symmetric (ceiling, ceiling) fallback on fixed-clock-only drivers.
   auto allUnsupported = [](int, unsigned int, unsigned int) -> int {
       ++armCalls;
       return NVML_ERROR_NOT_SUPPORTED;
   };
   g.nvml.setGpuLockedClocks = allUnsupported;
   DesiredSettings flattenToFlatten = flattened;
   flattenToFlatten.resetOcBeforeApply = true;
   flattenToFlatten.hasMemOffset = true;
   flattenToFlatten.lockMHz = 2800;
   tx = {};
   auto flattenPlan = linux_apply_clock_ceiling_plan(&g,tx,&flattenToFlatten, &flattened);
   CHECK(flattenPlan.required &&
         flattenPlan.reason == APPLY_CEILING_REASON_REQUESTED_FLATTEN &&
         !flattenPlan.symmetricFallbackAllowed);
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&flattenToFlatten, &flattened));
   CHECK(!tx.armed);

   DesiredSettings flattenToStock{};
   flattenToStock.resetOcBeforeApply = true;
   flattenToStock.hasMemOffset = true;
   flattenToStock.hasGpuOffset = true;
   tx = {};
   auto stockPlan = linux_apply_clock_ceiling_plan(&g,tx,&flattenToStock, &flattened);
   CHECK(stockPlan.required &&
         stockPlan.reason == APPLY_CEILING_REASON_RESET_DROPS_CAP &&
         !stockPlan.symmetricFallbackAllowed);
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&flattenToStock, &flattened));
   CHECK(!tx.armed);

   g.nvml.setGpuLockedClocks = fixedOnly;
   cap = 0;
   DesiredSettings flattenToHard = next;
   flattenToHard.resetOcBeforeApply = true;
   flattenToHard.hasMemOffset = true;
   tx = {};
   auto hardPlan = linux_apply_clock_ceiling_plan(&g,tx,&flattenToHard, &flattened);
   CHECK(hardPlan.required &&
         hardPlan.reason == APPLY_CEILING_REASON_REQUESTED_LOCK &&
         hardPlan.symmetricFallbackAllowed);
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&flattenToHard, &flattened));
   CHECK(tx.armed && cap == hardPlan.ceilingMHz);
   g.retainedTransitionCeilingMHz = 0;
   cap = 0;

   // Even when a non-resetting HARD request also writes memory over an
   // outgoing flatten, the requested HARD lock keeps symmetric fallback.
   DesiredSettings nonResetHard = flattenToHard;
   nonResetHard.resetOcBeforeApply = false;
   tx = {};
   auto nonResetHardPlan = linux_apply_clock_ceiling_plan(&g,tx,&nonResetHard, &flattened);
   CHECK(nonResetHardPlan.required &&
         nonResetHardPlan.reason == APPLY_CEILING_REASON_REQUESTED_LOCK &&
         nonResetHardPlan.symmetricFallbackAllowed);

   // Linux sparse memory-only Apply with committed == nullptr still detects a
   // live flattened/negative VF curve and requires maximum-only protection.
   g.freqOffsets[0] = -300000;
   tx = {};
   auto liveFlattenMemPlan = linux_apply_clock_ceiling_plan(&g,tx,&memory, nullptr);
   CHECK(liveFlattenMemPlan.required && liveFlattenMemPlan.arm &&
         !liveFlattenMemPlan.symmetricFallbackAllowed &&
         liveFlattenMemPlan.reason == APPLY_CEILING_REASON_MEMORY_DROPS_FLATTEN);
   cap = 0;
   CHECK(!linux_apply_arm_transition_ceiling(&g,tx,&memory, nullptr));
   CHECK(cap == 0);
   // Over an active HARD pin or a clean stock curve, sparse memory-only Apply
   // needs no extra ceiling.
   tx = {};
   CHECK(!linux_apply_clock_ceiling_plan(&g,tx,&memory, &old).required);
   g.freqOffsets[0] = 0;
   tx = {};
   CHECK(!linux_apply_clock_ceiling_plan(&g,tx,&memory, nullptr).required);
   g.retainedTransitionCeilingMHz = 0;
   cap = 0;
   g.nvml.setGpuLockedClocks = setCap;

   // Windows guard: resetting FLATTEN->HARD with memory still permits
   // symmetric fallback even if caller passed memoryMayDropFlatten=true.
   g_app.lockMode = LOCK_MODE_FLATTEN;
   ApplyClockCeilingGuard hardGuard(&flattenToHard, false, false, nullptr, true);
   CHECK(hardGuard.plan.required &&
         hardGuard.plan.reason == APPLY_CEILING_REASON_REQUESTED_LOCK &&
         hardGuard.plan.symmetricFallbackAllowed);
   ApplyClockCeilingGuard flattenGuard(&flattenToFlatten, false, false, nullptr, true);
   CHECK(flattenGuard.plan.required &&
         flattenGuard.plan.reason == APPLY_CEILING_REASON_REQUESTED_FLATTEN &&
         !flattenGuard.plan.symmetricFallbackAllowed);
   g_app = {};
 }
 // Reset power follows a verified stock curve. A failed curve leaves the
 // outgoing power target untouched.
 {
   struct ResetOrder { unsigned int order[4]; unsigned int count; bool curveOk; };
   const auto step = [](void* raw, unsigned int phase) -> bool {
       auto& reset = *static_cast<ResetOrder*>(raw);
       reset.order[reset.count++] = phase;
       return phase != LINUX_MUTATION_CURVE || reset.curveOk;
   };
   const unsigned int phases = LINUX_MUTATION_MEM_OFFSET | LINUX_MUTATION_POWER |
       LINUX_MUTATION_CURVE | LINUX_MUTATION_LOCK;
   ResetOrder ordered{{}, 0, true};
   CHECK(linux_execute_transaction(phases, step, nullptr, &ordered, true).success);
   CHECK(ordered.order[1] == LINUX_MUTATION_CURVE &&
         ordered.order[2] == LINUX_MUTATION_POWER && ordered.order[3] == LINUX_MUTATION_LOCK);
   ResetOrder failedCurve{};
   CHECK(!linux_execute_transaction(phases, step, nullptr, &failedCurve, true).success);
   CHECK(failedCurve.count == 2 && failedCurve.order[1] == LINUX_MUTATION_CURVE);
 }
 // Rejected arm through the real transaction and real rollback: no old-pin reset.
 cap=2500;resets=0;refuseArm=true;tx = {};
 linux_apply_ceiling_note_outgoing(tx,&old);tx.outgoingCeilingMHz=2500;
 ProbeContext context{&g,&next,&snapshot,&tx};
 auto failed=linux_execute_transaction(LINUX_MUTATION_LOCK_CEILING,probeStep,probeRollback,&context);
 CHECK(!failed.success&&failed.rollbackAttempted);CHECK(resets==0&&cap==2500);
 refuseArm=false;
 // A clamp this GPU has never had is not a clamp it declined.
 // nvmlDeviceSetGpuLockedClocks is Volta-and-newer; on Pascal -- a family this
 // program fully supports -- every form answers NOT_SUPPORTED. Refusing on that
 // meant refusing every profile switch away from an undervolt, because
 // RESET_DROPS_CAP fires for exactly that shape. The rule now separates the two.
 {
   // Declined, on hardware that CAN hold a clamp: still refused, both reasons.
   CHECK(apply_clock_ceiling_transition_must_refuse(true,APPLY_CEILING_ARM_REFUSED,
     APPLY_CEILING_REASON_RESET_DROPS_CAP));
   CHECK(apply_clock_ceiling_transition_must_refuse(true,APPLY_CEILING_ARM_REFUSED,
     APPLY_CEILING_REASON_REQUESTED_LOCK));
   // Absent from the GPU, and the request names a lock of its own: still
   // refused, because the final lock step would fail on the same call anyway
   // and refusing writes no hardware at all.
   CHECK(apply_clock_ceiling_transition_must_refuse(true,APPLY_CEILING_ARM_UNSUPPORTED,
     APPLY_CEILING_REASON_REQUESTED_LOCK));
   // FLATTEN is a VF-curve end state, so an absent NVML hard pin cannot veto it.
   auto flatten=apply_clock_ceiling_plan(true,true,LOCK_MODE_FLATTEN,2400,true,true,true,2500);
   CHECK(flatten.reason==APPLY_CEILING_REASON_REQUESTED_FLATTEN);
   CHECK(!apply_clock_ceiling_transition_must_refuse(true,APPLY_CEILING_ARM_UNSUPPORTED,
     flatten.reason));
   CHECK(apply_clock_ceiling_proceeds_unprotected(true,APPLY_CEILING_ARM_UNSUPPORTED,
     flatten.reason));
   CHECK(apply_clock_ceiling_transition_must_refuse(true,APPLY_CEILING_ARM_REFUSED,
     flatten.reason));
   CHECK(apply_clock_control_proven_absent(true,false,false));
   CHECK(!apply_clock_control_proven_absent(true,true,false));
   CHECK(!apply_clock_control_proven_absent(true,false,true));
   CHECK(!apply_clock_control_proven_absent(false,false,false));
   // Absent from the GPU, request names no lock: proceeds, loudly.
   CHECK(!apply_clock_ceiling_transition_must_refuse(true,APPLY_CEILING_ARM_UNSUPPORTED,
     APPLY_CEILING_REASON_RESET_DROPS_CAP));
   CHECK(apply_clock_ceiling_proceeds_unprotected(true,APPLY_CEILING_ARM_UNSUPPORTED,
     APPLY_CEILING_REASON_RESET_DROPS_CAP));
   CHECK(!apply_clock_ceiling_proceeds_unprotected(true,APPLY_CEILING_ARM_UNSUPPORTED,
     APPLY_CEILING_REASON_REQUESTED_LOCK));
   CHECK(!apply_clock_ceiling_proceeds_unprotected(true,APPLY_CEILING_ARM_REFUSED,
     APPLY_CEILING_REASON_RESET_DROPS_CAP));
   // An installed clamp never "proceeds unprotected", and a transition that
   // needed no protection is not a refusal.
   CHECK(!apply_clock_ceiling_proceeds_unprotected(true,APPLY_CEILING_ARM_INSTALLED,
     APPLY_CEILING_REASON_RESET_DROPS_CAP));
   CHECK(!apply_clock_ceiling_transition_must_refuse(false,APPLY_CEILING_ARM_REFUSED,
     APPLY_CEILING_REASON_RESET_DROPS_CAP));
   // A missing entry point is the same fact as NOT_SUPPORTED, and the plan
   // carries it so the arming site does not have to infer it.
   auto absent=apply_clock_ceiling_plan(true,false,LOCK_MODE_NONE,0,false,true,true,2500);
   CHECK(absent.required&&!absent.arm&&absent.clampControlAbsent);
   CHECK(absent.reason==APPLY_CEILING_REASON_RESET_DROPS_CAP);
   auto present=apply_clock_ceiling_plan(true,false,LOCK_MODE_NONE,0,true,true,true,2500);
   CHECK(present.required&&present.arm&&!present.clampControlAbsent);
 }
 // The same distinction through the real Linux arming phase.
 {
   DesiredSettings unlocked{};unlocked.resetOcBeforeApply=true;
   unlocked.hasGpuOffset=true;unlocked.gpuOffsetMHz=-100;
   DesiredSettings undervolt{};g.freqOffsets[0]=-200000;
   // Pascal-shaped driver: every form NOT_SUPPORTED, request names no lock.
   refuseArm=true;armRefusalCode=NVML_ERROR_NOT_SUPPORTED;
   tx = {};linux_apply_ceiling_note_outgoing(tx,&undervolt);
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&unlocked,&undervolt));
   CHECK(tx.armResult==APPLY_CEILING_ARM_UNSUPPORTED);
   CHECK(!tx.armed&&tx.plan.required);
   // Same driver, but the request needs an NVML HARD pin: refuse before writes.
   DesiredSettings pinned=unlocked;pinned.hasLock=true;
   pinned.lockMode=LOCK_MODE_HARD;pinned.lockMHz=2400;
   tx = {};linux_apply_ceiling_note_outgoing(tx,&undervolt);
   CHECK(!linux_apply_arm_transition_ceiling(&g,tx,&pinned,&undervolt));
   CHECK(tx.armResult==APPLY_CEILING_ARM_UNSUPPORTED);
   // Both NVML commands are unsupported on Pascal. Curve FLATTEN and a
   // lock-free transition still complete without issuing a reset, while a
   // retained cap or capable family continues to treat reset refusal as real.
   DesiredSettings flat=unlocked;flat.hasLock=true;
   flat.lockMode=LOCK_MODE_FLATTEN;flat.lockMHz=2400;
   g.family=GPU_FAMILY_PASCAL;refuseReset=true;resets=0;
   tx = {};linux_apply_ceiling_note_outgoing(tx,&undervolt);
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&unlocked,&undervolt));
   CHECK(linux_apply_reset_baseline_locked_clocks(&g,tx,&unlocked));
   CHECK(linux_apply_write_final_lock(&g,tx,&unlocked));
   CHECK(resets==0);
   tx = {};linux_apply_ceiling_note_outgoing(tx,&undervolt);
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&flat,&undervolt));
   CHECK(linux_apply_reset_baseline_locked_clocks(&g,tx,&flat));
   CHECK(linux_apply_write_final_lock(&g,tx,&flat));
   CHECK(resets==0);
   LinuxHardwareSnapshot pascalSnapshot{};pascalSnapshot.valid=true;
   pascalSnapshot.gpuOffsetValid=true;pascalSnapshot.memOffsetValid=true;
   pascalSnapshot.curveValid=true;
   int oldOffsetWrites=clockOffsetWrites,oldCurveWrites=curveOffsetWrites;
   char pascalErr[128]{};
   // A binding whose write identity was revoked (it may address another card)
   // gets no rollback write at all; the caller keeps recovery state.
   g.writeIdentityResolved=false;
   CHECK(!linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,
     LINUX_MUTATION_RESET_BASELINE|LINUX_MUTATION_CURVE,pascalErr,sizeof(pascalErr)));
   CHECK(clockOffsetWrites==oldOffsetWrites&&curveOffsetWrites==oldCurveWrites);
   g.writeIdentityResolved=true;
   CHECK(linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,
     LINUX_MUTATION_RESET_BASELINE|LINUX_MUTATION_CURVE,pascalErr,sizeof(pascalErr)));
   CHECK(clockOffsetWrites==oldOffsetWrites+1&&curveOffsetWrites==oldCurveWrites+1);
   pascalSnapshot.curveOffsetsExact=true;pascalSnapshot.curveOffsetsHz[0]=15000500;
   pascalSnapshot.curveMask[0]=true;
   CHECK(linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,
     LINUX_MUTATION_CURVE,pascalErr,sizeof(pascalErr)));
   CHECK(lastCurveExact&&lastCurveOffsetHz==15000500);
   int oldMemoryWrites=memoryOffsetWrites;
   oldCurveWrites=curveOffsetWrites;
   CHECK(linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,
     LINUX_MUTATION_RESET_BASELINE,pascalErr,sizeof(pascalErr)));
   CHECK(curveOffsetWrites==oldCurveWrites+1&&memoryOffsetWrites==oldMemoryWrites);
   // Execute the production Apply baseline with and without a memory request.
   // Both preserve memory until its own phase; failed baselines do too.
   for(bool includeMemory:{false,true}) {
     DesiredSettings request{};request.hasMemOffset=includeMemory;
     CHECK(linux_apply_reset_baseline(&g,tx,&request));
     CHECK(memoryOffsetWrites==oldMemoryWrites);
   }
   {
     DesiredSettings request{}; request.hasGpuOffset=true;
     request.authoring.graphicsPrecise=1; request.authoring.graphicsSurface=DESIRED_GRAPHICS_GLOBAL;
     CHECK(linux_apply_reset_baseline(&g,tx,&request));
     CHECK(lastGraphicsOffsetMHz==0&&lastGraphicsOffsetSurface==CLOCK_OFFSET_SURFACE_GLOBAL);
     pascalSnapshot.gpuOffsetValid=pascalSnapshot.gpuOffsetExact=true;
     pascalSnapshot.gpuOffsetSurface=CLOCK_OFFSET_SURFACE_GLOBAL; pascalSnapshot.gpuOffsetMHz=-247;
     CHECK(linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,LINUX_MUTATION_GPU_OFFSET,pascalErr,sizeof(pascalErr)));
     CHECK(lastGraphicsOffsetMHz==-247&&lastGraphicsOffsetSurface==CLOCK_OFFSET_SURFACE_GLOBAL);
     int oldClockWrites=clockOffsetWrites; pascalSnapshot.gpuOffsetSurface=0;
     CHECK(!linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,LINUX_MUTATION_GPU_OFFSET,pascalErr,sizeof(pascalErr)));
     CHECK(clockOffsetWrites==oldClockWrites);
     pascalSnapshot.gpuOffsetValid=pascalSnapshot.gpuOffsetExact=false;
   }
   oldCurveWrites=curveOffsetWrites;
   CHECK(linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,
     LINUX_MUTATION_MEM_OFFSET,pascalErr,sizeof(pascalErr)));
   CHECK(memoryOffsetWrites==oldMemoryWrites+1&&curveOffsetWrites==oldCurveWrites+1);
   CHECK(lastCurveExact&&lastCurveOffsetHz==15000500);
   pascalSnapshot.memOffsetExact=true;pascalSnapshot.memOffsetEffectiveMHz=247;
   pascalSnapshot.memOffsetSurface=1;
   pascalSnapshot.memOffsetMHz=123;
   CHECK(linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,
     LINUX_MUTATION_MEM_OFFSET,pascalErr,sizeof(pascalErr)));
   CHECK(lastMemoryOffsetMHz==247&&lastMemoryOffsetSurface==1);
   int verifiedMemoryWrites=memoryOffsetWrites;
   pascalSnapshot.memOffsetSurface=0;
   CHECK(!linux_backend_restore_snapshot(&g,tx,&pascalSnapshot,
     LINUX_MUTATION_MEM_OFFSET,pascalErr,sizeof(pascalErr)));
   CHECK(memoryOffsetWrites==verifiedMemoryWrites);
   pascalSnapshot.memOffsetSurface=1;
   CHECK(resets==0);
   g.retainedTransitionCeilingMHz=2300;
   CHECK(!linux_apply_reset_baseline_locked_clocks(&g,tx,&flat));
   CHECK(resets==1);
   g.retainedTransitionCeilingMHz=0;g.family=GPU_FAMILY_TURING;
   // "Not supported" with nothing set means there is nothing to release, on
   // any family.  Any other refusal still counts.
   CHECK(linux_apply_reset_baseline_locked_clocks(&g,tx,&flat));
   CHECK(resets==2);
   resetRefusalCode=1;
   CHECK(!linux_apply_reset_baseline_locked_clocks(&g,tx,&flat));
   resetRefusalCode=NVML_ERROR_NOT_SUPPORTED;
   CHECK(resets==3);
   g.family=GPU_FAMILY_UNKNOWN;refuseReset=false;
   // A generic refusal on capable hardware keeps refusing even without a lock.
   armRefusalCode=1;
   tx = {};linux_apply_ceiling_note_outgoing(tx,&undervolt);
   CHECK(!linux_apply_arm_transition_ceiling(&g,tx,&unlocked,&undervolt));
   CHECK(tx.armResult==APPLY_CEILING_ARM_REFUSED);
   // No entry point at all is the absent case, not the declined one.
   Api saved=g.nvml;g.nvml.setGpuLockedClocks=nullptr;
   tx = {};linux_apply_ceiling_note_outgoing(tx,&undervolt);
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&unlocked,&undervolt));
   CHECK(tx.armResult==APPLY_CEILING_ARM_UNSUPPORTED);
   CHECK(!linux_apply_arm_transition_ceiling(&g,tx,&pinned,&undervolt));
   g.nvml=saved;refuseArm=false;armRefusalCode=1;g.freqOffsets[0]=0;
   // Hand the fixture back exactly the state the rollback cases below expect:
   // an outgoing HARD pin on record, which is what decides whether a restored
   // curve is one that needs a pin to be safe.
   tx = {};linux_apply_ceiling_note_outgoing(tx,&old);
 }
 // Re-establish low protection BEFORE restoring a previous HARD curve after a
 // higher final pin, release, or failed baseline. Never unlock on rollback.
 for(unsigned int mask:{(unsigned int)LINUX_MUTATION_LOCK_CEILING,
       (unsigned int)LINUX_MUTATION_RESET_BASELINE,
       (unsigned int)(LINUX_MUTATION_CURVE|LINUX_MUTATION_LOCK)}){
   cap=3000;resets=0;tx.outgoingCeilingMHz=2500;
   char err[128]{};CHECK(!linux_backend_restore_snapshot(&g,tx,&snapshot,mask,err,sizeof(err)));
   CHECK(cap==2500&&resets==0);
 }
 tx = {};
 CHECK(linux_outgoing_ceiling_mhz(&g,nullptr)==2500);
 CHECK(linux_outgoing_state_holds_clocks_down(&g,nullptr));
 {
   // Reset keeps its pre-write bound for a later phase failure and for
   // daemon persistence recovery after the hardware restriction is released.
   char detail[128]{};
   linux_reset_capture_rollback_ceiling(&g,tx,&old);
   CHECK(tx.outgoingCeilingMHz == 2500 && tx.outgoingHadHardPin);
   CHECK(linux_apply_write_final_lock(&g,tx,&next));
   const int beforeMemory = memoryOffsetWrites;
   snapshot.memOffsetValid = true;
   snapshot.memOffsetMHz = 30;
   CHECK(!linux_backend_restore_snapshot(&g,tx,&snapshot,
       LINUX_MUTATION_GPU_OFFSET | LINUX_MUTATION_MEM_OFFSET | LINUX_MUTATION_LOCK,
       detail, sizeof(detail)));
   CHECK(cap == 2500 && memoryOffsetWrites == beforeMemory + 1 && lastMemoryOffsetMHz == 60);
   snapshot.memOffsetValid = false;
 }
 CHECK(linux_apply_write_final_lock(&g,tx,&next));
 CHECK(g.retainedTransitionCeilingMHz==0);
 // Captured offsets (including zero) stay independent of sampled MHz,
 // graphics-offset components and the scalar-shift projection adjustment.
 {
   DesiredSettings d{};d.hasGpuOffset=true;d.gpuOffsetMHz=400;
   d.curvePointCaptured[1]=d.curvePointCaptured[2]=1;
   d.curvePointCapturedOffsetHz[2]=-15000000;
   bool populated[VF_NUM_POINTS]{},tail[VF_NUM_POINTS]{},mask[VF_NUM_POINTS]{},explicitMask[VF_NUM_POINTS]{};
   int offsets[VF_NUM_POINTS]{},freq[VF_NUM_POINTS]{},target[VF_NUM_POINTS]{},shift[VF_NUM_POINTS]{};
   for(int i=0;i<4;++i){populated[i]=true;freq[i]=2400000;shift[i]=400000;}
   CHECK(apply_build_curve_targets(&d,true,false,false,LOCK_MODE_NONE,-1,0,false,0,0,0,
     populated,offsets,freq,tail,target,mask,d.gpuOffsetMHz,shift));
   CHECK(mask[1]&&mask[2]&&target[1]==0&&target[2]==-15000);
   d.curvePointCapturedOffsetHz[2]=-15000500;
   CHECK(apply_build_curve_targets(&d,true,false,false,LOCK_MODE_NONE,-1,0,false,0,0,0,
     populated,offsets,freq,tail,target,mask,d.gpuOffsetMHz,shift));
   CHECK(mask[2]&&target[2]==-15000&&d.curvePointCapturedOffsetHz[2]==-15000500);
   d.curvePointCapturedOffsetHz[2]=15000500;
   CHECK(apply_build_curve_targets(&d,true,false,false,LOCK_MODE_NONE,-1,0,false,0,0,0,
     populated,offsets,freq,tail,target,mask,d.gpuOffsetMHz,shift));
   CHECK(target[2]==15000&&d.curvePointCapturedOffsetHz[2]==15000500);
   for(const long long outside:{-1000000500LL,1000000500LL}){
     d.curvePointCapturedOffsetHz[2]=outside;
     CHECK(!apply_build_curve_targets(&d,true,false,false,LOCK_MODE_NONE,-1,0,false,0,0,0,
       populated,offsets,freq,tail,target,mask,d.gpuOffsetMHz,shift));
   }
   d.curvePointCapturedOffsetHz[2]=-15000000;
   g_app.curve[1].freq_kHz=2000000;g_app.curve[2].freq_kHz=2100000;
   g_app.freqOffsets[1]=0;g_app.freqOffsets[2]=-15000;
   g_app.vfOffsetsHzValid=true;g_app.freqOffsetsHz[1]=0;g_app.freqOffsetsHz[2]=-15000000;
   char detail[128]{};
   CHECK(apply_verify_curve_targets(&d,explicitMask,target,true,false,false,
     LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   g_app.freqOffsets[1]=1;
   g_app.freqOffsetsHz[1]=500; // unchanged zero-kHz projection is insufficient
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,false,false,
     LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   g_app.freqOffsetsHz[1]=0;g_app.vfOffsetsHzValid=false;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,false,false,
     LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   g_app.freqOffsets[1]=0;g_app.freqOffsets[2]=0;
   d.hasCurvePoint[1]=true;
   CurveTargetBuildFailure buildFailure{};
   CHECK(!apply_build_curve_targets(&d,true,false,false,LOCK_MODE_NONE,-1,0,false,0,0,0,
     populated,offsets,freq,tail,target,mask,0,nullptr,&buildFailure));
   CHECK(buildFailure.reason==CURVE_TARGET_BUILD_INVALID_INTENT);
   // Anchor and explicit point out-of-range failures capture physical detail for recovery diagnostics.
   {
     DesiredSettings over{}; over.hasLock=true; over.lockMode=LOCK_MODE_FLATTEN;
     over.lockCi=2; over.lockMHz=2450;
     bool pop2[VF_NUM_POINTS]{}, tail2[VF_NUM_POINTS]{}, mask2[VF_NUM_POINTS]{};
     int off2[VF_NUM_POINTS]{}, freq2[VF_NUM_POINTS]{}, tgt2[VF_NUM_POINTS]{};
     for(int i=0;i<5;++i){pop2[i]=true;freq2[i]=1365000+i*30000;tail2[i]=i>=2;}
     CurveTargetBuildFailure anchorFail{};
     CHECK(!apply_build_curve_targets(&over,true,false,true,LOCK_MODE_FLATTEN,2,2450,false,0,0,0,
       pop2,off2,freq2,tail2,tgt2,mask2,0,nullptr,&anchorFail));
     CHECK(anchorFail.reason==CURVE_TARGET_BUILD_OFFSET_OUT_OF_RANGE&&anchorFail.isAnchor&&
       anchorFail.ci==2&&anchorFail.targetMHz==2450&&anchorFail.baseKHz==1425000&&
       anchorFail.offsetKHz==1025000);
     DesiredSettings ptOver{}; ptOver.hasCurvePoint[1]=true; ptOver.curvePointMHz[1]=2410;
     CurveTargetBuildFailure ptFail{};
     CHECK(!apply_build_curve_targets(&ptOver,true,false,false,LOCK_MODE_NONE,-1,0,false,0,0,0,
       pop2,off2,freq2,tail2,tgt2,mask2,0,nullptr,&ptFail));
     CHECK(ptFail.reason==CURVE_TARGET_BUILD_OFFSET_OUT_OF_RANGE&&!ptFail.isAnchor&&
       ptFail.ci==1&&ptFail.targetMHz==2410&&ptFail.baseKHz==1395000&&
       ptFail.offsetKHz==1015000);
   }
 }
 // Exact explicit targets override selective policy for every lock mode.
 for(int mode=0;mode<3;++mode){
   DesiredSettings d{};d.hasGpuOffset=true;d.gpuOffsetMHz=300;
   d.hasCurvePoint[1]=true;d.curvePointMHz[1]=2500;
   bool populated[VF_NUM_POINTS]{},tail[VF_NUM_POINTS]{},mask[VF_NUM_POINTS]{},explicitMask[VF_NUM_POINTS]{};
   int offsets[VF_NUM_POINTS]{},freq[VF_NUM_POINTS]{},target[VF_NUM_POINTS]{};
   for(int i=0;i<4;++i){populated[i]=true;freq[i]=2400000;tail[i]=i>=2;}
   explicitMask[1]=true;
   CHECK(apply_build_curve_targets(&d,true,false,mode!=0,(LockMode)mode,2,2800,true,1,0,0,
     populated,offsets,freq,tail,target,mask,d.gpuOffsetMHz,nullptr));
   CHECK(target[1]==100000);CHECK(target[0]==0);
   for(int i=0;i<4;++i)g_app.curve[i].freq_kHz=i>=2?2800000:2500000;
   char detail[128]{};g_app.curve[1].freq_kHz=2700000;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,true,mode!=0,(LockMode)mode,tail,2800,detail,sizeof(detail)));
   g_app.curve[1].freq_kHz=2500000;
   CHECK(apply_verify_curve_targets(&d,explicitMask,target,true,true,mode!=0,(LockMode)mode,tail,2800,detail,sizeof(detail)));
   g_app.curve[1].freq_kHz=0;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,true,mode!=0,(LockMode)mode,tail,2800,detail,sizeof(detail)));
   // Same delta intent remains stable when the sampled base changes.
   freq[1]+=30000;
   CHECK(apply_build_curve_targets(&d,true,false,mode!=0,(LockMode)mode,2,2800,true,1,0,0,
     populated,offsets,freq,tail,target,mask,d.gpuOffsetMHz,nullptr));CHECK(target[1]==70000);
 }
 // User repro: excluded point 69 has offset zero, but its derived 2295 MHz
 // preview becomes 2407 MHz after the driver reshapes the curve. It is not an
 // explicit absolute target. Check real offsets on first/repeat applies.
 {
   DesiredSettings d{};d.hasCurvePoint[69]=true;d.curvePointMHz[69]=2295;
   bool explicitMask[VF_NUM_POINTS]{},tail[VF_NUM_POINTS]{};
   int target[VF_NUM_POINTS]{};char detail[128]{};
   for(int mode=0;mode<3;++mode)for(unsigned int mhz:{2295u,2407u,2392u,2422u}){
     g_app.curve[69].freq_kHz=mhz*1000;g_app.freqOffsets[69]=0;
     CHECK(apply_verify_curve_targets(&d,explicitMask,target,true,true,mode!=0,(LockMode)mode,tail,2957,detail,sizeof(detail)));
   }
   // A real extra offset must fail even when MHz happens to match the old
   // preview. A negative-offset refusal must also fail (zero is higher).
   g_app.curve[69].freq_kHz=2295000;g_app.freqOffsets[69]=100000;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,true,false,LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   target[69]=-100000;g_app.freqOffsets[69]=0;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,true,false,LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   // Explicit absolute targets retain their authority with matching offsets.
   explicitMask[69]=true;target[69]=0;g_app.curve[69].freq_kHz=2407000;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,true,false,LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   // HARD-tail readback remains diagnostic; FLATTEN must prove the target.
   tail[69]=true;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,true,true,LOCK_MODE_FLATTEN,tail,2295,detail,sizeof(detail)));
   CHECK(apply_verify_curve_targets(&d,explicitMask,target,true,true,true,LOCK_MODE_HARD,tail,2295,detail,sizeof(detail)));
 }
 // 2026-09-17 under-load repro. Profile 4 stores point 70 as base 2322 MHz
 // with curve_semantics=base_plus_gpu_offset, so loading it reconstructs
 // 2322+475 = 2797 MHz. Under 99% load the driver reports the stock base one
 // whole VF bin higher (2352), so the same correct +475000 kHz offset reads
 // back as 2827 MHz. Holding that point to the reconstructed absolute failed
 // the apply, and the correction loop then rewrote identical offsets until an
 // unrelated watchdog tore the service down.
 {
   DesiredSettings d{};
   d.hasCurvePoint[70]=true;d.curvePointMHz[70]=2797;
   d.hasGpuOffset=true;d.gpuOffsetMHz=475;d.curvePointFromGpuOffset[70]=true;
   bool explicitMask[VF_NUM_POINTS]{},tail[VF_NUM_POINTS]{};
   int target[VF_NUM_POINTS]{};char detail[128]{};
   target[70]=475000;g_app.freqOffsets[70]=475000;
   // The load-shifted readback is accepted in BOTH routings: the offset is the
   // intent, and it verified exactly.
   for(int selective=0;selective<2;++selective){
     g_app.curve[70].freq_kHz=2827000;
     CHECK(apply_verify_curve_targets(&d,explicitMask,target,true,selective!=0,false,
       LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
     g_app.curve[70].freq_kHz=2797000;
     CHECK(apply_verify_curve_targets(&d,explicitMask,target,true,selective!=0,false,
       LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   }
   // Offset authority is not a licence: an offset the driver pushed ABOVE what
   // was asked still fails, however plausible the MHz looks.
   g_app.freqOffsets[70]=505000;g_app.curve[70].freq_kHz=2797000;
   CHECK(!apply_verify_curve_targets(&d,explicitMask,target,true,true,false,
     LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   // A genuinely user-typed absolute point keeps absolute authority: same
   // readback, same 30 MHz miss, still a failure.
   DesiredSettings typed{};
   typed.hasCurvePoint[70]=true;typed.curvePointMHz[70]=2797;
   bool typedMask[VF_NUM_POINTS]{};typedMask[70]=true;
   g_app.freqOffsets[70]=475000;g_app.curve[70].freq_kHz=2827000;
   CHECK(!apply_verify_curve_targets(&typed,typedMask,target,true,true,false,
     LOCK_MODE_NONE,tail,0,detail,sizeof(detail)));
   // Target building must not re-derive a reconstructed point from the live
   // base. The requested offset survives a base that moved under load; the old
   // absolute-minus-live-base rule produced 445000 for the shifted sample.
   bool populated[VF_NUM_POINTS]{},mask[VF_NUM_POINTS]{};
   int offsets[VF_NUM_POINTS]{},freq[VF_NUM_POINTS]{};
   populated[70]=true;
   for(int baseMHz:{2322,2352}){
     freq[70]=baseMHz*1000;offsets[70]=0;
     int built[VF_NUM_POINTS]{};
     CHECK(apply_build_curve_targets(&d,true,false,false,LOCK_MODE_NONE,0,0,true,70,0,0,
       populated,offsets,freq,tail,built,mask,d.gpuOffsetMHz,nullptr));
     CHECK(built[70]==475000);CHECK(mask[70]);
     // Negative control: the SAME request without provenance is the pre-fix
     // rule, and it tracks the shifted base instead of the asked-for offset.
     DesiredSettings typedSame=d;typedSame.curvePointFromGpuOffset[70]=false;
     int legacy[VF_NUM_POINTS]{};
     CHECK(apply_build_curve_targets(&typedSame,true,false,false,LOCK_MODE_NONE,0,0,true,70,0,0,
       populated,offsets,freq,tail,legacy,mask,typedSame.gpuOffsetMHz,nullptr));
     CHECK(legacy[70]==2797000-baseMHz*1000);
   }
   // Per-point, not per-request: hand-editing one field of a loaded profile
   // leaves that point a real absolute target while its neighbours stay
   // projections. A single request-wide flag would have mis-verified point 71.
   {
     DesiredSettings mixed{};
     mixed.hasGpuOffset=true;mixed.gpuOffsetMHz=475;
     mixed.hasCurvePoint[70]=true;mixed.curvePointMHz[70]=2797;
     mixed.curvePointFromGpuOffset[70]=true;
     mixed.hasCurvePoint[71]=true;mixed.curvePointMHz[71]=2900;
     bool mixedMask[VF_NUM_POINTS]{};mixedMask[71]=true;
     int mixedTarget[VF_NUM_POINTS]{};char mixedDetail[128]{};
     bool mixedTail[VF_NUM_POINTS]{};
     mixedTarget[70]=475000;mixedTarget[71]=475000;
     g_app.freqOffsets[70]=475000;g_app.curve[70].freq_kHz=2827000;
     g_app.freqOffsets[71]=475000;g_app.curve[71].freq_kHz=2900000;
     CHECK(apply_verify_curve_targets(&mixed,mixedMask,mixedTarget,true,true,false,
       LOCK_MODE_NONE,mixedTail,0,mixedDetail,sizeof(mixedDetail)));
     // The typed neighbour still fails on its own absolute readback.
     g_app.curve[71].freq_kHz=2930000;
     CHECK(!apply_verify_curve_targets(&mixed,mixedMask,mixedTarget,true,true,false,
       LOCK_MODE_NONE,mixedTail,0,mixedDetail,sizeof(mixedDetail)));
   }
 }
 // Profile 1's shape, and the rule that was briefly INVERTED here. Its curve
 // section stores `point74_mhz=2902` with `point74_offset_khz=0` -- and stores
 // offset 0 for the flatten tail too, which unambiguously needs a large
 // NEGATIVE offset. So that field is hardware state at save time, not intent:
 // the MHz is the intent. Treating a zero saved offset as "this point wants
 // nothing" made slot 1 apply cleanly while leaving points 74/75 at stock,
 // 465 and 360 MHz below the profile, and report success for it.
 {
   DesiredSettings stock{};
   stock.hasCurvePoint[74]=true;stock.curvePointMHz[74]=2902;
   // No provenance: nothing projected this, so it keeps absolute authority.
   bool mask74[VF_NUM_POINTS]{};mask74[74]=true;
   bool tail74[VF_NUM_POINTS]{};
   int target74[VF_NUM_POINTS]{};char detail74[128]{};
   g_app.freqOffsets[74]=465000;
   g_app.curve[74].freq_kHz=2902000;
   CHECK(apply_verify_curve_targets(&stock,mask74,target74,true,false,false,
     LOCK_MODE_NONE,tail74,0,detail74,sizeof(detail74)));
   // Landing at stock instead of the asked-for frequency is a FAILURE, not a
   // success with a quiet note. This is the assertion the inverted rule broke.
   g_app.freqOffsets[74]=0;g_app.curve[74].freq_kHz=2437000;
   CHECK(!apply_verify_curve_targets(&stock,mask74,target74,true,false,false,
     LOCK_MODE_NONE,tail74,0,detail74,sizeof(detail74)));
   // And the target really does chase the base for such a point, because here
   // the caller is genuinely asking to land on a frequency.
   bool pop74[VF_NUM_POINTS]{},bmask[VF_NUM_POINTS]{};
   int off74[VF_NUM_POINTS]{},freq74[VF_NUM_POINTS]{};
   pop74[74]=true;
   for(int baseMHz:{2437,2467}){
     freq74[74]=baseMHz*1000;off74[74]=0;
     int built74[VF_NUM_POINTS]{};
     CHECK(apply_build_curve_targets(&stock,true,false,false,LOCK_MODE_NONE,0,0,false,0,0,0,
       pop74,off74,freq74,tail74,built74,bmask,stock.gpuOffsetMHz,nullptr));
     CHECK(built74[74]==2902000-baseMHz*1000);CHECK(bmask[74]);
   }
 }
 // The correction loop's base must be the CURRENT one. Profile 1 under load:
 // the reset-time sample said base 2407, so every pass recomputed the same
 // 495000 offset and the point stayed at 2932 against a 2902 target. Recovering
 // the base from the fresh readback (2932 - 495000 = 2437) asks for 465000,
 // which is the offset that actually lands the point. The locked tail already
 // used the live base and converged in one pass every time, which is exactly
 // the asymmetry the log showed.
 {
   CurvePointOffsetRequest stale{};
   stale.fromGpuOffset=false;stale.absoluteMHz=2902;
   stale.liveBaseKHz=2407000;
   CHECK(curve_point_target_offset_khz(&stale)==495000);
   CurvePointOffsetRequest fresh{};
   fresh.fromGpuOffset=false;fresh.absoluteMHz=2902;
   fresh.liveBaseKHz=curve_point_stock_base_khz(2932000,495000);
   CHECK(fresh.liveBaseKHz==2437000);
   CHECK(curve_point_target_offset_khz(&fresh)==465000);
   // Absolute, not cumulative: feeding the result back in is a fixed point
   // once the point lands, instead of compounding pass after pass.
   CurvePointOffsetRequest landed{};
   landed.fromGpuOffset=false;landed.absoluteMHz=2902;
   landed.liveBaseKHz=curve_point_stock_base_khz(2902000,465000);
   CHECK(curve_point_target_offset_khz(&landed)==465000);
 }
 // The shared offset policy. Four sites used to re-derive this independently;
 // the correction loop's private copy is what overwrote an already-correct
 // offset-0 point with +495000 kHz after an unrelated TAIL miss sent the apply
 // into correction (2026-09-17, profile 1 under load).
 {
   // Offset intent ignores the base entirely -- that is the whole point, since
   // the base is the thing that moves under load.
   for(long long baseKHz:{2302000LL,2332000LL,2602000LL,0LL}){
     CurvePointOffsetRequest want{};
     want.fromGpuOffset=true;want.gpuOffsetComponentKHz=475000;
     want.absoluteMHz=2797;want.liveBaseKHz=baseKHz;
     CHECK(curve_point_target_offset_khz(&want)==475000);
     // A profile with no GPU offset asks for exactly zero, at any base.
     want.gpuOffsetComponentKHz=0;want.absoluteMHz=2902;
     CHECK(curve_point_target_offset_khz(&want)==0);
   }
   // A genuine absolute still tracks the base, because there the caller really
   // is asking to land on a frequency.
   CurvePointOffsetRequest typed{};
   typed.fromGpuOffset=false;typed.gpuOffsetComponentKHz=475000;
   typed.absoluteMHz=2902;typed.liveBaseKHz=2902000;
   CHECK(curve_point_target_offset_khz(&typed)==0);
   typed.liveBaseKHz=2872000;
   CHECK(curve_point_target_offset_khz(&typed)==30000);
   // Negative bases cannot make the offset run away.
   typed.liveBaseKHz=-5000;
   CHECK(curve_point_target_offset_khz(&typed)==2902000);
   CHECK(curve_point_stock_base_khz(2932000,495000)==2437000);
   CHECK(curve_point_stock_base_khz(100,5000)==0);
   // The target builder must agree with the policy for the same point, which
   // is the property the correction loop broke by keeping its own copy.
   DesiredSettings d{};
   d.hasCurvePoint[74]=true;d.curvePointMHz[74]=2902;
   d.curvePointFromGpuOffset[74]=true;
   bool pop[VF_NUM_POINTS]{},msk[VF_NUM_POINTS]{},tl[VF_NUM_POINTS]{};
   int offs[VF_NUM_POINTS]{},frq[VF_NUM_POINTS]{},built[VF_NUM_POINTS]{};
   pop[74]=true;frq[74]=2437000;offs[74]=0;
   CHECK(apply_build_curve_targets(&d,true,false,false,LOCK_MODE_NONE,0,0,false,0,0,0,
     pop,offs,frq,tl,built,msk,d.gpuOffsetMHz,nullptr));
   CurvePointOffsetRequest same{};
   same.fromGpuOffset=true;same.gpuOffsetComponentKHz=0;
   same.absoluteMHz=2902;same.liveBaseKHz=2437000;
   CHECK(built[74]==(int)curve_point_target_offset_khz(&same));
   // Preserve the existing full-component target when the uniform GPU offset
   // uses a separate API. This fixture checks emitted VF targets, without
   // assuming how a physical driver composes the two controls.
   DesiredSettings pre{};
   pre.hasGpuOffset=true;pre.gpuOffsetMHz=475;
   pre.hasCurvePoint[70]=true;pre.curvePointMHz[70]=2797;pre.curvePointFromGpuOffset[70]=true;
   pre.hasCurvePoint[71]=true;pre.curvePointMHz[71]=2900;
   bool preTail[VF_NUM_POINTS]{};preTail[72]=preTail[73]=true;
   pop[70]=pop[71]=pop[72]=pop[73]=true;
   frq[70]=2797000;frq[71]=2850000;frq[72]=2900000;frq[73]=2950000;
   int preBuilt[VF_NUM_POINTS]{};
   CHECK(apply_build_curve_targets(&pre,true,false,true,LOCK_MODE_FLATTEN,72,2950,false,0,475,0,
     pop,offs,frq,preTail,preBuilt,msk,pre.gpuOffsetMHz,nullptr));
   CHECK(preBuilt[70]==475000);CHECK(msk[70]);
   CHECK(preBuilt[71]==50000);CHECK(preBuilt[72]==50000);
   // Measured NVML shift (Pascal..Ada separate route): the provenance point
   // gets only the part of its component the NVML write did not already move
   // it by.  Typed and tail points are unaffected (their bases already carry
   // the shift).  Full shift -> 0; no shift -> the full component as before.
   {
     int shift[VF_NUM_POINTS]{};shift[70]=475000;shift[71]=475000;shift[72]=475000;
     int measured[VF_NUM_POINTS]{};
     CHECK(apply_build_curve_targets(&pre,true,false,true,LOCK_MODE_FLATTEN,72,2950,false,0,475,0,
       pop,offs,frq,preTail,measured,msk,pre.gpuOffsetMHz,shift));
     CHECK(measured[70]==0);CHECK(measured[71]==50000);CHECK(measured[72]==50000);
     shift[70]=0;
     CHECK(apply_build_curve_targets(&pre,true,false,true,LOCK_MODE_FLATTEN,72,2950,false,0,475,0,
       pop,offs,frq,preTail,measured,msk,pre.gpuOffsetMHz,shift));
     CHECK(measured[70]==475000);
     shift[70]=460000;  // a driver clamp near the top: only the remainder
     CHECK(apply_build_curve_targets(&pre,true,false,true,LOCK_MODE_FLATTEN,72,2950,false,0,475,0,
       pop,offs,frq,preTail,measured,msk,pre.gpuOffsetMHz,shift));
     CHECK(measured[70]==15000);
   }
   // The bounded shift (curve_point_bounded_scalar_shift_khz): post minus pre
   // base, kept between 0 and the written offset so a positive offset can
   // never be raised by the compensation.
   CHECK(curve_point_bounded_scalar_shift_khz(2400000,0,2875000,0,475000)==475000);
   CHECK(curve_point_bounded_scalar_shift_khz(2400000,0,2400000,0,475000)==0);
   CHECK(curve_point_bounded_scalar_shift_khz(2400000,0,2385000,0,475000)==0);       // drift down
   CHECK(curve_point_bounded_scalar_shift_khz(2400000,0,2900000,0,475000)==475000);  // drift up
   CHECK(curve_point_bounded_scalar_shift_khz(2400000,100000,2975000,100000,475000)==475000);
   CHECK(curve_point_bounded_scalar_shift_khz(2400000,0,2300000,0,-100000)==-100000);
   CHECK(curve_point_bounded_scalar_shift_khz(2400000,0,2450000,0,-100000)==0);
   CHECK(curve_point_scalar_shift_measurable(false,true,true));
   CHECK(!curve_point_scalar_shift_measurable(true,true,true));   // VF-table route
   CHECK(!curve_point_scalar_shift_measurable(false,false,true)); // nothing written
   CHECK(!curve_point_scalar_shift_measurable(false,true,false)); // first sample not NVML-free
   // The apply's measurement step over whole curves.
   {
     int preF[VF_NUM_POINTS]{},preO[VF_NUM_POINTS]{},postF[VF_NUM_POINTS]{},postO[VF_NUM_POINTS]{};
     int s[VF_NUM_POINTS]{};
     preF[70]=2400000;postF[70]=2875000;           // readback moved by the full offset
     preF[71]=2450000;postF[71]=2450000;           // readback did not move
     preF[72]=2500000;postF[72]=2900000;postO[72]=0; // clamped: moved 400 of 475
     CHECK(apply_measure_provenance_scalar_shift(&pre,false,true,true,475000,preF,preO,postF,postO,s));
     CHECK(s[70]==475000);CHECK(s[71]==0);CHECK(s[72]==400000);CHECK(s[0]==0);
     // Not measurable, VF-table route, or no provenance point: no shift at all.
     s[70]=1;
     CHECK(!apply_measure_provenance_scalar_shift(&pre,false,true,false,475000,preF,preO,postF,postO,s));
     CHECK(s[70]==0);
     CHECK(!apply_measure_provenance_scalar_shift(&pre,true,true,true,475000,preF,preO,postF,postO,s));
     DesiredSettings typedOnly=pre;typedOnly.curvePointFromGpuOffset[70]=false;
     CHECK(!apply_measure_provenance_scalar_shift(&typedOnly,false,true,true,475000,preF,preO,postF,postO,s));
   }
   // Interactive stored-lock anchor with no lock MHz in the request: a typed
   // anchor keeps its MHz; a provenance anchor follows its offset over today's
   // base (stored 2797 was projected over a base one bin lower than now).
   CHECK(curve_point_stored_lock_anchor_khz(true,false,2797,2827000,475000,475000,true)==2797000);
   CHECK(curve_point_stored_lock_anchor_khz(true,true,2797,2827000,475000,475000,true)==2827000);
   // Separate NVML route: retain the stored anchor, whatever the VF readback.
   CHECK(curve_point_stored_lock_anchor_khz(true,true,2797,2827000,0,475000,false)==2797000);
   CHECK(curve_point_stored_lock_anchor_khz(true,true,2797,2827000,475000,475000,false)==2797000);
   // No request point: the live value, as before.
   CHECK(curve_point_stored_lock_anchor_khz(false,false,0,2827000,475000,0,true)==2827000);
   CHECK(curve_point_stored_lock_anchor_khz(false,false,0,2827000,0,475000,false)==2827000);
   CHECK(curve_point_stored_lock_anchor_khz(false,true,0,-5,0,0,false)==0);
 }
 // Real reset sequencing: VF-global must never invoke the scalar helper.
 for(int vfGlobal=0;vfGlobal<2;++vfGlobal)for(int scalarFails=0;scalarFails<2;++scalarFails)
 for(int curveFails=0;curveFails<2;++curveFails){
   int scalar=0,curve=0;
   auto recovered=reset_core_clock_controls(vfGlobal,true,
     [&](){++scalar;return !scalarFails;},[&](){++curve;return !curveFails;}, [](){return true;});
   CHECK(scalar==(vfGlobal?0:1));CHECK(curve==((!vfGlobal&&scalarFails)?0:1));
   CHECK(apply_recovery_permits_release(recovered)==((vfGlobal||!scalarFails)&&!curveFails));
 }

 // Same population but newer sample must replace the first complete sample.
 g_app=App{};samples[0]={true,true,2500000};samples[1]={true,true,2600000};samples[2]={true,true,2700000};
 sampleIndex=0;bool offsetsOk=false;
 CHECK(read_live_curve_snapshot_settled(3,0,&offsetsOk));
 CHECK(offsetsOk&&g_app.curve[0].freq_kHz==2700000&&g_app.freqOffsets[0]==2700);
 CHECK(g_app.vfFrequenciesHzValid&&g_app.vfOffsetsHzValid&&
   g_app.curveFrequencyHz[0]==2700000500LL&&g_app.freqOffsetsHz[0]==2700500);
 // Latest read failure cannot silently reuse older success as verification.
 for(int failure=0;failure<3;++failure){
   samples[2]={failure!=0,failure!=1,failure==2?0u:2700000u};sampleIndex=0;
   CHECK(!read_live_curve_snapshot_settled(3,0,&offsetsOk));CHECK(!offsetsOk);
   CHECK(!g_app.vfFrequenciesHzValid&&!g_app.vfOffsetsHzValid&&
     g_app.curveFrequencyHz[0]==2600000500LL&&g_app.freqOffsetsHz[0]==2600500);
 }
 CHECK(vf_offset_zero_readback_is_benign(100000,0,400000,500000));
 CHECK(!vf_offset_zero_readback_is_benign(-100000,0,400000,500000));
 CHECK(!vf_offset_zero_readback_is_benign(100000,0,2500000,500000));
 CHECK(!vf_offset_zero_readback_is_benign(100000,0,0,500000));
 {
  // Point 0 reads back zero like a refused one.  Only another point that moved proves it.
  const bool written[3]={true,true,true}, onlyZero[3]={true,false,false}, zero[3]={true,false,false};
  const bool dropped[3]={false,false,false}, moved[3]={false,true,true};
  bool landed=false;
  CHECK(!vf_zero_readbacks_prove_refusal(written,dropped,zero,3,false,&landed)&&!landed);
  CHECK(!vf_zero_readbacks_prove_refusal(written,dropped,zero,3,true,&landed)&&!landed);
  CHECK(vf_zero_readbacks_prove_refusal(written,moved,zero,3,false,&landed)&&landed);
  CHECK(vf_zero_readbacks_prove_refusal(onlyZero,dropped,zero,3,false,&landed));
  landed=false;
  CHECK(!vf_zero_readbacks_prove_refusal(onlyZero,dropped,zero,3,false,&landed));
  CHECK(vf_zero_readbacks_prove_refusal(onlyZero,dropped,zero,3,true,&landed)&&!landed);
 }
 CHECK(!apply_recovery_permits_release(ApplyRecoveryResult{}));
 CHECK(!apply_clock_witness_counts_toward_verdict(true,false,true));
 CHECK(apply_clock_witness_counts_toward_verdict(true,false,false));
 // Scoped cleanup can remove an owned flatten without a global reset.
 {
   DesiredSettings cleanup{},previousFlat{};
   cleanup.hasLock=true;previousFlat.hasLock=true;previousFlat.lockMode=LOCK_MODE_FLATTEN;
   previousFlat.lockMHz=1500;g_app.lockMode=LOCK_MODE_FLATTEN;g_app.transitionClockCapActive=false;
   CHECK(!ApplyClockCeilingGuard(&cleanup).plan.required);
   CHECK(ApplyClockCeilingGuard(&cleanup,true).plan.required);
   tx = {};
   CHECK(!linux_apply_clock_ceiling_plan(&g,tx,&cleanup,&previousFlat).required);
   tx.scopedCurveTransition=true;
   CHECK(linux_apply_clock_ceiling_plan(&g,tx,&cleanup,&previousFlat).required);
   tx = {};CHECK(!tx.scopedCurveTransition);
 }
 g_nvml_api=g.nvml;
 const auto ownLock=[]{g_app.lockMode=g_app.appliedLockMode=LOCK_MODE_HARD;g_app.appliedLockFreq=2500;};
 ownLock();
 // A guard's destructor never releases an abandoned/partly written state.
 cap=2500;resets=0;
 {ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_INSTALLED);}
 CHECK(cap==2500&&resets==0&&g_app.transitionClockCapActive);
 for(int scalarFails=0;scalarFails<2;++scalarFails)for(int curveFails=0;curveFails<2;++curveFails){
   failScalar=scalarFails;failCurve=curveFails;scalarWrites=curveWrites=0;resets=0;ownLock();
   {ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_INSTALLED);
    char result[256]{};CHECK(!apply_recover_clock_failure(guard,"injected partial write",result,sizeof(result)));
    // The service claims "returned to stock" only from this exact sentence.
    CHECK((std::strstr(result,GC_APPLY_RECOVERY_VERIFIED_TEXT)!=nullptr)==(!scalarFails&&!curveFails));}
   CHECK(scalarWrites==1);CHECK(curveWrites==(scalarFails?0:1));
   CHECK(resets==(!scalarFails&&!curveFails?1:0));
   // Only a verified stock curve ends the lock record; otherwise a retry needs it.
   CHECK(service_lock_markers_claim_lock(g_app)==(scalarFails||curveFails));
 }

 // Late failure after final release must acquire protection again before reset.
 failScalar=false;failCurve=true;scalarWrites=curveWrites=0;resets=0;ownLock();
 {ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_INSTALLED);
  resetCap(0);guard.adopt("final release");CHECK(!guard.armed&&cap==0);
  char result[256]{};CHECK(!apply_recover_clock_failure(guard,"late fan failure",result,sizeof(result)));
  CHECK(cap==2500&&scalarWrites==1&&curveWrites==1);}
 CHECK(g_app.transitionClockCapActive&&g_app.transitionClockCapMHz==2500);
 // Even a failed final setter may have installed a higher cap before failure.
 {ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_INSTALLED);
  cap=3000;char result[256]{};
  CHECK(!apply_recover_clock_failure(guard,"partial final pin write",result,sizeof(result)));
  CHECK(cap==2500);}
 // A re-arm the driver refuses must not take away the limit that already holds
 // the half-written curve down.  The outgoing profile was flattened, so there is
 // no hard lock to fall back to.
 const App lockedApp=g_app;g_app.transitionClockCapActive=false;
 g_app.lockMode=LOCK_MODE_FLATTEN;g_app.appliedLockMode=LOCK_MODE_NONE;g_app.appliedLockFreq=0;
 g_app.curve[0].freq_kHz=2500000;
 {ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_INSTALLED);
  refuseArm=true;armRefusalCode=1;resets=0;const int before=scalarWrites;char result[256]{};
  CHECK(!apply_recover_clock_failure(guard,"half-written curve",result,sizeof(result)));
  CHECK(std::strstr(result,"Recovery stopped")&&scalarWrites==before);
  CHECK(cap==2500&&resets==0&&g_app.transitionClockCapActive&&g_app.transitionClockCapMHz==2500);}
 // Nor may the next Apply, which then still says truthfully that nothing changed.
 {ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_REFUSED);
  CHECK(cap==2500&&resets==0&&g_app.transitionClockCapActive&&!guard.limitMayRemain);}
 g_app=lockedApp;
 // The driver set the clamp, reported an error, and then refused the undo: the
 // limit goes on record and the message does not claim that nothing changed.
 // Without locked-clock control there is nothing that could remain.
 for(int noControl=0;noControl<2;++noControl){
  const App saved=g_app;g_app.transitionClockCapActive=false;g_app.transitionClockCapMHz=0;
  g_app.appliedLockMode=LOCK_MODE_NONE;g_app.appliedLockFreq=0;
  refuseReset=true;resetRefusalCode=noControl?NVML_ERROR_NOT_SUPPORTED:NVML_ERROR_UNKNOWN;
  ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_REFUSED);
  char message[512]{};guard.refusal_message(message,sizeof(message));
  CHECK(guard.limitMayRemain==!noControl&&g_app.transitionClockCapActive==!noControl);
  CHECK(noControl||g_app.transitionClockCapMHz==guard.plan.ceilingMHz);
  CHECK((std::strstr(message,"No clock settings were changed")!=nullptr)==(noControl!=0));
  refuseReset=false;resetRefusalCode=NVML_ERROR_NOT_SUPPORTED;g_app=saved;
 }
 // The undo puts an owned hard lock back; when that fails, the lock stays on
 // record as the lock it is, not as a temporary limit any Apply may release.
 {const App saved=g_app;g_app.transitionClockCapActive=false;ownLock();
  ApplyClockCeilingGuard guard(&next);CHECK(guard.arm()==APPLY_CEILING_ARM_REFUSED);
  CHECK(guard.limitMayRemain&&!g_app.transitionClockCapActive&&g_app.appliedLockFreq==2500);g_app=saved;}
 refuseArm=false;armRefusalCode=NVML_ERROR_NOT_SUPPORTED;
 // The next apply uses a retained cap even when intent/curve markers changed.
 g_app.lockMode=LOCK_MODE_NONE;g_app.curve[0].freq_kHz=3600000;
 CHECK(apply_outgoing_ceiling_mhz()==2500);
 {
   DesiredSettings split{};split.hasLock=true;split.lockMode=LOCK_MODE_FLATTEN;split.lockMHz=1000;
   g_app={};g_app.gpuFamily=GPU_FAMILY_UNKNOWN;
   g={};g.family=GPU_FAMILY_UNKNOWN;g.nvml.setGpuLockedClocks=setCap;g.nvml.resetGpuLockedClocks=resetCap;
   g_nvml_api=g.nvml;cap=0;refuseArm=true;armRefusalCode=NVML_ERROR_NOT_SUPPORTED;
   const auto before=armCalls;
   {ApplyClockCeilingGuard guarded(&split,false,true);guarded.arm();
    CHECK(guarded.must_refuse_transition());CHECK(!guarded.armed);}
   CHECK(armCalls==before+1&&cap==0);
   tx = {};
   CHECK(!linux_apply_arm_transition_ceiling(&g,tx,&split,nullptr,true));
   CHECK(!tx.armed&&armCalls==before+2&&cap==0);
   {ApplyClockCeilingGuard historical(&split);historical.arm();CHECK(!historical.must_refuse_transition());}
   tx = {};CHECK(linux_apply_arm_transition_ceiling(&g,tx,&split,nullptr));
   refuseArm=false;
   {ApplyClockCeilingGuard guarded(&split,false,true);guarded.arm();CHECK(!guarded.must_refuse_transition());guarded.adopt("fixture");}
   CHECK(cap==1000);cap=0;
 }
 {
   LinuxGpuState pending{}; LinuxHardwareSnapshot before{}; before.valid=true;
   pending.graphicsRecovery.attempted=GRAPHICS_SCALAR_RECOVERY_ALL;
   char why[160]{}; const auto writesBefore=clockOffsetWrites;
   CHECK(!linux_backend_restore_snapshot(&pending,tx,&before,LINUX_MUTATION_GPU_OFFSET,why,sizeof(why)));
   CHECK(pending.graphicsRecovery.covered==GRAPHICS_SCALAR_RECOVERY_ALL);
   CHECK(pending.graphicsRecovery.uncertain==GRAPHICS_SCALAR_RECOVERY_ALL);
   CHECK(clockOffsetWrites==writesBefore);
   pending.graphicsRecovery={};
   pending.graphicsRecovery.covered=GRAPHICS_SCALAR_RECOVERY_GLOBAL;
   pending.graphicsRecovery.ownedSurface=CLOCK_OFFSET_SURFACE_GLOBAL;
   CHECK(linux_backend_restore_snapshot(&pending,tx,&before,0,why,sizeof(why)));
   CHECK(!pending.graphicsRecovery.covered&&!pending.graphicsRecovery.ownedSurface);
   CHECK(clockOffsetWrites==writesBefore);
 }
 {
   LinuxGpuState pending{}; pending.family=GPU_FAMILY_PASCAL;
   pending.graphicsRecovery.covered=pending.graphicsRecovery.attempted=GRAPHICS_SCALAR_RECOVERY_P0;
   LinuxHardwareSnapshot before{};before.valid=before.gpuOffsetValid=before.gpuOffsetExact=before.curveValid=true;
   before.gpuOffsetSurface=CLOCK_OFFSET_SURFACE_P0;before.gpuOffsetMHz=71;
   before.graphicsPreimage.validMask=before.graphicsPreimage.covered=GRAPHICS_SCALAR_RECOVERY_P0;
   before.graphicsPreimage.p0MHz=71;char why[160]{};
   curveRestoreClobbersGraphics=true;
   CHECK(!linux_backend_restore_snapshot(&pending,tx,&before,LINUX_MUTATION_GPU_OFFSET|LINUX_MUTATION_CURVE,why,sizeof(why)));
   CHECK(pending.graphicsRecovery.covered==GRAPHICS_SCALAR_RECOVERY_P0);
   CHECK(pending.graphicsRecovery.uncertain==GRAPHICS_SCALAR_RECOVERY_P0);
   curveRestoreClobbersGraphics=false;
   CHECK(linux_backend_restore_snapshot(&pending,tx,&before,LINUX_MUTATION_GPU_OFFSET|LINUX_MUTATION_CURVE,why,sizeof(why)));
   CHECK(!pending.graphicsRecovery.uncertain&&lastGraphicsOffsetMHz==71);
 }
 for(const auto range:{vf_offset_range_from_probe(true,0,500000),
                      vf_offset_range_from_probe(true,-400000,250000),
                      vf_offset_range_from_probe(true,INT_MIN,INT_MAX),
                      vf_offset_range_from_probe(true,0,0),vf_offset_range_fallback()}){
   CHECK(vf_offset_range_permits_khz(range,vf_offset_range_flatten_floor_khz(range)));
   CHECK(vf_offset_range_supports_flatten(range)==(range.minKHz<0));
   CHECK(vf_offset_range_hard_limit_khz(range)>0);
 }
 CHECK(!vf_offset_range_permits_khz(vf_offset_range_from_probe(true,-400000,250000),400000));
 {
   // APPLY-11 guard lifecycle: lockless VF-only ignoring NVML_ERROR_INVALID_ARGUMENT on min=0,
   // lockless replace-profile reset dropping outgoing cap + post-reset modeled tightening + fail-safe retention.
   g_app = {}; g_app.gpuFamily = GPU_FAMILY_UNKNOWN;
   g = {}; g.family = GPU_FAMILY_UNKNOWN; g.nvml.setGpuLockedClocks = setCap; g.nvml.resetGpuLockedClocks = resetCap;
   g_nvml_api = g.nvml; cap = 0; refuseArm = true; armRefusalCode = 2; /* NVML_ERROR_INVALID_ARGUMENT */
   DesiredSettings vfOnly{}; vfOnly.hasCurvePoint[2] = 1; vfOnly.curvePointMHz[2] = 1500;
   const int callsBefore = armCalls;
   {
     ApplyClockCeilingGuard guard(&vfOnly);
     guard.arm();
     CHECK(!guard.must_refuse_transition() && !guard.armed);
   }
   tx = {};
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&vfOnly, nullptr) && !tx.armed);
   CHECK(armCalls == callsBefore && cap == 0);

   refuseArm = false; armRefusalCode = NVML_ERROR_NOT_SUPPORTED;
   DesiredSettings prevLock{}; prevLock.hasLock = 1; prevLock.lockMode = LOCK_MODE_FLATTEN; prevLock.lockMHz = 1800;
   DesiredSettings rep{}; rep.resetOcBeforeApply = 1; rep.hasGpuOffset = 1; rep.gpuOffsetMHz = 100;
   g_app.lockMode = LOCK_MODE_FLATTEN; g_app.lockedFreq = 1800;
   g_app.curve[0].freq_kHz = 1800000; g_app.freqOffsets[0] = -100000;
   g.curve[0].freq_kHz = 1800000; g.freqOffsets[0] = -100000;
   ApplyClockCeilingPlan tightened{};
   tightened.arm = tightened.required = true; tightened.ceilingMHz = 1400;
   tightened.reason = APPLY_CEILING_REASON_MODELED_CURVE_TRANSITION;
   {
     ApplyClockCeilingGuard guard(&rep, true, false);
     CHECK(guard.plan.arm && guard.plan.required &&
           guard.plan.reason == APPLY_CEILING_REASON_RESET_DROPS_CAP && guard.plan.ceilingMHz == 1800);
     CHECK(guard.arm() == APPLY_CEILING_ARM_INSTALLED && cap == 1800);
     char why[160]{};
     CHECK(guard.apply_modeled_plan(tightened, &rep, why, sizeof(why)) && cap == 1400);
     refuseArm = true;
     ApplyClockCeilingPlan narrower = tightened; narrower.ceilingMHz = 1100;
     CHECK(!guard.apply_modeled_plan(narrower, &rep, why, sizeof(why)));
     CHECK(guard.armed && guard.plan.ceilingMHz == 1400 && cap == 1400);
     refuseArm = false;
     resetCap(0); guard.adopt("clean release");
   }
   CHECK(cap == 0);
   tx = {};
   linux_apply_ceiling_note_outgoing(tx,&prevLock);
   tx.outgoingCeilingMHz = 1800;
   tx.scopedCurveTransition = true;
   CHECK(linux_apply_arm_transition_ceiling(&g,tx,&rep, &prevLock) && tx.armed && cap == 1800);
   char lWhy[160]{};
   CHECK(linux_apply_arm_modeled_post_reset(&g,tx,&rep, tightened, lWhy, sizeof(lWhy)) && cap == 1400);
   refuseArm = true;
   ApplyClockCeilingPlan narrower = tightened; narrower.ceilingMHz = 1100;
   CHECK(!linux_apply_arm_modeled_post_reset(&g,tx,&rep, narrower, lWhy, sizeof(lWhy)));
   CHECK(tx.armed && tx.plan.ceilingMHz == 1400 && cap == 1400);
   refuseArm = false; resetCap(0); tx = {}; tx.scopedCurveTransition = false;

   // Lockless reset with no outgoing cap arms post-reset and clears on clean finish, refuses cleanly on clamp rejection.
   g_app.lockMode = LOCK_MODE_NONE; g_app.lockedFreq = 0; g_app.curve[0].freq_kHz = 0; g_app.freqOffsets[0] = 0;
   g_app.transitionClockCapActive = false; g_app.transitionClockCapMHz = 0;
   {
     ApplyClockCeilingGuard guard(&rep);
     CHECK(!guard.plan.arm);
     char why[160]{};
     CHECK(guard.apply_modeled_plan(tightened, &rep, why, sizeof(why)) && guard.armed && cap == 1400 &&
           g_app.transitionClockCapActive && g_app.transitionClockCapMHz == 1400);
     resetCap(0); guard.adopt("clean release");
   }
   CHECK(cap == 0);
   refuseArm = true;
   {
     ApplyClockCeilingGuard guard(&rep);
     char why[160]{};
     CHECK(!guard.apply_modeled_plan(tightened, &rep, why, sizeof(why)) && !guard.armed && cap == 0);
   }
   refuseArm = false;
 }
 if(int modeled=modeled_transition_backend_cases())return modeled;
 if(int ceilingTx=linux_ceiling_transaction_cases())return ceilingTx;
 return 0;
}
#undef CHECK
} // namespace clock_transition_fixture
int run_clock_transition_tests(){return clock_transition_fixture::run();}
