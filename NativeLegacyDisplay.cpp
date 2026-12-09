#include "NativeLegacyRequest.h"
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reuse the unchanged original generic framebuffer implementation. Unknown
// backend leaves stop; this class is not yet a published system display.
#include "OriginalLegacyFramebufferABI.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/semaphore.h>
#include <mach/task.h>
#include <sys/proc.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
extern "C" __attribute__((noreturn)) void native_legacy_backend_guard(unsigned,void *,void *);
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" bool native_legacy_gop_mapping_observed(IOService *,IOMemoryMap *,uint32_t,uint32_t);
extern "C" void native_legacy_registration_observed(IOService *);
extern "C" void native_legacy_swap_stage(unsigned);
extern "C" void native_legacy_client_enter(task_t,uint32_t);
extern "C" void native_legacy_client_observed(IOReturn,IOUserClient *);
extern "C" void native_legacy_pm_observed(unsigned,IOReturn,unsigned long);
extern "C" volatile uint32_t native_h868_start_diag[16];
extern "C" volatile uint32_t native_h868_pattern_diag[16];
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *),native_legacy_surface_allocation(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" void native_legacy_frame_observed(unsigned kind,uint64_t count,uint64_t minx,uint64_t miny,uint64_t maxx,uint64_t maxy);
extern "C" void native_legacy_frame_colors_observed(const uint32_t *colors,const uint64_t *counts,uint64_t other);
extern "C" void native_legacy_frame_pair_capture(const volatile void *,uint64_t,uint64_t,
    const volatile void *,uint64_t,uint64_t,uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,uint32_t);
extern "C" void native_legacy_surface_record(uintptr_t,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,uint64_t,uint32_t);
extern "C" uint32_t native_legacy_surface_id(OSObject *);
extern "C" uint64_t native_legacy_probe_now_us(void);
extern "C" unsigned native_legacy_swap_seq(void);
extern "C" void native_legacy_surface_scan(uintptr_t,uint32_t,uint32_t,uint32_t);
extern "C" void native_legacy_swap_validation_observed(bool,unsigned,const void *,const void *);

/* H899: CoreBrightness and QuartzCore's libEDR expect a backlight service that
 * conforms to AppleARMBacklight and publishes IODisplayParameters. H898
 * published backlight-control on the framebuffer without either companion,
 * which made selector 6 return kIOReturnTimeout about once every five seconds.
 * The bootloader keeps the OP5 panel backlight enabled, so this service exposes
 * the existing panel state and accepts brightness requests without touching
 * another I2C controller. */
namespace {
constexpr uint32_t kH899MaxLevel = 4095;
constexpr uint32_t kH899MinNits = 2;
constexpr uint32_t kH899MidNits = 140;
constexpr uint32_t kH899MaxNits = 500;
const OSMetaClass *gH899AppleBacklightMeta = nullptr;
}

class NativeLegacyBacklight : public IOService {
    OSDeclareDefaultStructors(NativeLegacyBacklight)
    uint32_t level = kH899MaxLevel;
    static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) {
        return gH899AppleBacklightMeta;
    }
    bool impersonateAppleARMBacklight() {
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gH899AppleBacklightMeta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        if (name) name->release();
        if (!gH899AppleBacklightMeta) {
            IOLog("NATIVE_H899_BACKLIGHT: conformance=failed reason=metaclass-missing\n");
            return false;
        }
#if __has_feature(ptrauth_calls)
        IOLog("NATIVE_H899_BACKLIGHT: conformance=failed reason=arm64e-vtable\n");
        return false;
#else
        enum { kSlots = 320, kGetMetaClassSlot = 7 };
        uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
        if (!copy) return false;
        memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
        copy[kGetMetaClassSlot] = reinterpret_cast<uintptr_t>(&NativeLegacyBacklight::appleMetaClass);
        __asm__ volatile("dmb ish" ::: "memory");
        *reinterpret_cast<uintptr_t **>(this) = copy;
        return true;
#endif
    }
    void publishParameters() {
        OSDictionary *brightness = OSDictionary::withCapacity(3);
        OSDictionary *milliNits = OSDictionary::withCapacity(3);
        OSDictionary *parameters = OSDictionary::withCapacity(2);
        OSNumber *min = OSNumber::withNumber(0ULL, 32);
        OSNumber *max = OSNumber::withNumber((uint64_t)kH899MaxLevel, 32);
        OSNumber *value = OSNumber::withNumber((uint64_t)level, 32);
        OSNumber *minMilli = OSNumber::withNumber((uint64_t)kH899MinNits * 1000ULL, 32);
        OSNumber *maxMilli = OSNumber::withNumber((uint64_t)kH899MaxNits * 1000ULL, 32);
        OSNumber *valueMilli = OSNumber::withNumber((uint64_t)level * kH899MaxNits * 1000ULL / kH899MaxLevel, 32);
        if (brightness && milliNits && parameters && min && max && value && minMilli && maxMilli && valueMilli) {
            brightness->setObject("min", min);
            brightness->setObject("max", max);
            brightness->setObject("value", value);
            milliNits->setObject("min", minMilli);
            milliNits->setObject("max", maxMilli);
            milliNits->setObject("value", valueMilli);
            parameters->setObject("brightness", brightness);
            parameters->setObject("BrightnessMilliNits", milliNits);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(valueMilli);
        OSSafeReleaseNULL(maxMilli);
        OSSafeReleaseNULL(minMilli);
        OSSafeReleaseNULL(value);
        OSSafeReleaseNULL(max);
        OSSafeReleaseNULL(min);
        OSSafeReleaseNULL(parameters);
        OSSafeReleaseNULL(milliNits);
        OSSafeReleaseNULL(brightness);

        OSDictionary *calibration = OSDictionary::withCapacity(9);
        if (!calibration) return;
        const struct { const char *key; uint32_t nits; } fields[] = {
            {"lMinProduct", kH899MinNits}, {"lMidProduct", kH899MidNits}, {"lMaxProduct", kH899MaxNits},
            {"lMinPanel", kH899MinNits}, {"lMidPanel", kH899MidNits}, {"lMaxPanel", kH899MaxNits},
        };
        for (const auto &field : fields) {
            if (OSNumber *number = OSNumber::withNumber((uint64_t)field.nits << 16, 32)) {
                calibration->setObject(field.key, number);
                number->release();
            }
        }
        const char *const zeroKeys[] = {"current-for-max-backlight", "current-for-mid-backlight", "hardware-max-current-limit"};
        for (const char *key : zeroKeys) {
            if (OSNumber *zero = OSNumber::withNumber(0ULL, 32)) {
                calibration->setObject(key, zero);
                zero->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        if (!impersonateAppleARMBacklight()) return false;
        setProperty("NativeSandboxGrantProcess", "backboardd");
        setProperty("backlight-control", kOSBooleanTrue);
        publishParameters();
        registerService();
        IOLog("NATIVE_H899_BACKLIGHT: conformance=AppleARMBacklight published=1 level=%u hardware=fixed-bootloader\n", level);
        return true;
    }
    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"));
        if (!brightness) return kIOReturnSuccess;
        const uint64_t requested = brightness->unsigned32BitValue();
        level = requested > kH899MaxLevel ? kH899MaxLevel : (uint32_t)requested;
        publishParameters();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(NativeLegacyBacklight, IOService)

static NativeLegacyBacklight *gNativeLegacyBacklight = nullptr;
static bool nativeLegacyPublishBacklight() {
    if (gNativeLegacyBacklight) return true;
    NativeLegacyBacklight *service = OSTypeAlloc(NativeLegacyBacklight);
    if (!service || !service->init()) {
        OSSafeReleaseNULL(service);
        IOLog("NATIVE_H899_BACKLIGHT: init=failed\n");
        return false;
    }
    IOPlatformExpert *platform = IOService::getPlatform();
    if (!platform || !service->attach(platform) || !service->start(platform)) {
        if (service->getProvider()) service->detach(platform);
        service->release();
        IOLog("NATIVE_H899_BACKLIGHT: start=failed\n");
        return false;
    }
    gNativeLegacyBacklight = service;
    service->release();
    return true;
}

// Color-status panel inputs. These are diagnostics only; the panel is drawn
// from the UFS heartbeat so it remains visible even when the console scrolls.
extern "C" volatile uint32_t native_legacy_stage;
extern "C" volatile uint32_t native_boot_flags;
extern "C" volatile uint32_t native_legacy_client_calls;
extern "C" volatile uint32_t native_legacy_swap_validation_calls;
static volatile unsigned gSwapTrace;   /* H236fn: bounded kick/guard trace */
extern "C" volatile uint32_t native_legacy_transfer_calls;
extern "C" volatile int native_legacy_client_status;
extern "C" char native_legacy_client_comm[64];
extern "C" volatile uint32_t native_cpu_freq_state;

/* H776: overlay retirement + CPU observation (STATUS 597/614). The latch is
 * set once by the retirement observer when a real copy frame reports a
 * non-zero presented generation; from then on the four 128x128 diagnostic
 * cells are no longer painted and the framebuffer text sink is handed to the
 * display path. The five 16x16 status cells and the serial/h103 log paths are
 * deliberately untouched. native_cpu_seen_mask tallies cpu_number() at probe
 * entries so "how many cores actually run" is measured, not assumed. */
extern "C" volatile uint32_t native_overlay_retired;
extern "C" volatile uint32_t native_cpu_seen_mask;
extern "C" volatile uint32_t native_cpu_samples[8];
extern "C" void native_console_panel_handover(void);
extern "C" { extern volatile unsigned long long video_console_panel_counts[16]; }

/* H776: helper so every translation unit can tally the executing CPU without
 * pulling the kernel's cpu_number() prototype into its own include set. */
extern "C" void native_cpu_observe_here(void);

extern "C" void native_smp_snapshot(void);

/* H777 stage 0 (SMP audit doc, STATUS 619): read the ArmCpu SMP bookkeeping -
 * these globals exist in every build because ArmCpu is in the archive list.
 * Pure observation: no new work, no locks, one summary per 60 s. */
extern "C" volatile uint32_t armcpu_registered, armcpu_gic_ready, armcpu_smp_requested, armcpu_smp_running, armcpu_smp_conduit, armcpu_boot_mpidr;
extern "C" volatile uint32_t armcpu_smp_step[8], armcpu_smp_fail[8], armcpu_smp_mpidr[8], armcpu_smp_seen_mpidr[8];
extern "C" volatile int32_t armcpu_smp_psci_rc[8];
extern "C" volatile uint64_t armcpu_ipi_sent, armcpu_ipi_interrupts;
extern "C" volatile uint32_t armcpu_core_timer[8], armcpu_core_sgi[8];

extern "C" void native_smp_snapshot(void) {
    IOLog("NATIVE_SMP_STATE: present=%u max=%u online=%u pre=%u reg=%u gic=%u req=%u run=%u con=%u ipiS=%llu ipiR=%llu boot_mpidr=%x seen_mask=0x%x\n",
          ml_get_cpu_count(),ml_get_max_cpu_number(),ml_get_cpu_number_type(CLUSTER_TYPE_SMP,true,true),
          ml_get_cpu_number_type(CLUSTER_TYPE_SMP,true,false),armcpu_registered,armcpu_gic_ready,
          armcpu_smp_requested,armcpu_smp_running,armcpu_smp_conduit,armcpu_ipi_sent,armcpu_ipi_interrupts,
          armcpu_boot_mpidr,native_cpu_seen_mask);
    IOLog("NATIVE_SMP_STEP: id=0,1,2,3,4,5,6,7 step=%u,%u,%u,%u,%u,%u,%u,%u rc=%d,%d,%d,%d,%d,%d,%d,%d fail=%u,%u,%u,%u,%u,%u,%u,%u want=%x,%x,%x,%x,%x,%x,%x,%x\n",
          armcpu_smp_step[0],armcpu_smp_step[1],armcpu_smp_step[2],armcpu_smp_step[3],
          armcpu_smp_step[4],armcpu_smp_step[5],armcpu_smp_step[6],armcpu_smp_step[7],
          armcpu_smp_psci_rc[0],armcpu_smp_psci_rc[1],armcpu_smp_psci_rc[2],armcpu_smp_psci_rc[3],
          armcpu_smp_psci_rc[4],armcpu_smp_psci_rc[5],armcpu_smp_psci_rc[6],armcpu_smp_psci_rc[7],
          armcpu_smp_fail[0],armcpu_smp_fail[1],armcpu_smp_fail[2],armcpu_smp_fail[3],
          armcpu_smp_fail[4],armcpu_smp_fail[5],armcpu_smp_fail[6],armcpu_smp_fail[7],
          armcpu_smp_mpidr[0],armcpu_smp_mpidr[1],armcpu_smp_mpidr[2],armcpu_smp_mpidr[3],
          armcpu_smp_mpidr[4],armcpu_smp_mpidr[5],armcpu_smp_mpidr[6],armcpu_smp_mpidr[7]);
    IOLog("NATIVE_SMP_RUN: id=0,1,2,3,4,5,6,7 seen=%x,%x,%x,%x,%x,%x,%x,%x tmr=%u,%u,%u,%u,%u,%u,%u,%u sgi=%u,%u,%u,%u,%u,%u,%u,%u sched=%u,%u,%u,%u,%u,%u,%u,%u\n",
          armcpu_smp_seen_mpidr[0],armcpu_smp_seen_mpidr[1],armcpu_smp_seen_mpidr[2],armcpu_smp_seen_mpidr[3],
          armcpu_smp_seen_mpidr[4],armcpu_smp_seen_mpidr[5],armcpu_smp_seen_mpidr[6],armcpu_smp_seen_mpidr[7],
          armcpu_core_timer[0],armcpu_core_timer[1],armcpu_core_timer[2],armcpu_core_timer[3],
          armcpu_core_timer[4],armcpu_core_timer[5],armcpu_core_timer[6],armcpu_core_timer[7],
          armcpu_core_sgi[0],armcpu_core_sgi[1],armcpu_core_sgi[2],armcpu_core_sgi[3],
          armcpu_core_sgi[4],armcpu_core_sgi[5],armcpu_core_sgi[6],armcpu_core_sgi[7],
          native_cpu_samples[0],native_cpu_samples[1],native_cpu_samples[2],native_cpu_samples[3],
          native_cpu_samples[4],native_cpu_samples[5],native_cpu_samples[6],native_cpu_samples[7]);
}

/* ml_get_max_cpu_number()/ml_get_cpu_count() come from <machine/machine_routines.h>
 * (int return) - re-declaring them here breaks the compile, same trap as cpu_number(). */
// H210: resample the OSM state from the 1 Hz heartbeat before repainting.
extern "C" void sheng_cpufreq_tick(void);
extern "C" volatile uint32_t native_h103_slot_state;
// H410: USB CDC live-log status exported by the device-side CheeseburgerUsb
// driver. started=EP0/CDC bring-up entered, connected=host configured the CDC
// data endpoints, active=Bulk-IN log frames are completing now. A paused H103
// disk sink is native_h103_slot_state==5 (cyan), deliberately not a USB colour.
extern "C" volatile uint32_t native_usb_status_started;
extern "C" volatile uint32_t native_usb_status_connected;
extern "C" volatile uint32_t native_usb_status_active;
extern "C" volatile uint32_t native_a540_accel_state;
// The surface of a rejected swap, as the validator read it: width, height, format, planes, stride, allocation, descriptor length.
extern "C" void native_legacy_surface_rejected(uint64_t,uint64_t,uint32_t,uint32_t,uint64_t,uint64_t,uint64_t);
extern "C" bool native_legacy_prepare_scanout(void);
extern "C" void native_legacy_transfer_observed(IOReturn,const void *,uint64_t);
extern "C" void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes);
extern "C" unsigned native_legacy_prepare_report(char *out,unsigned cap);
extern "C" void native_legacy_retirement_observed(IOService *);
/* H734b: beat counters from the probe TU - vsync three-state + retirement absolutes */
extern "C" void native_legacy_vsync_counts(unsigned *,unsigned long long *,unsigned long long *,unsigned long long *);
extern volatile uint32_t native_legacy_retirement_calls;
// GPU hand-off (boot-arg sheng-fb-gpu=1): the frame is offered to the privileged GPU client instead of being copied; the swap retires when the
// client reports the GPU copy done (native_legacy_gpu_complete). A refused offer or a failed copy uses the CPU copy below and is counted.
extern "C" bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height);
/* H616: the scanout target as the display driver holds it. [0] physical address,
 * [1] length, [2] width, [3] height, [4] row bytes, [5] v_baseAddr,
 * [6] physical segment count, [7] primary, [8] length of the first segment. */
extern "C" { volatile uint64_t native_legacy_scanout[10]; }
extern "C" void native_legacy_gpu_fallback_observed(int status);
extern "C" volatile uint64_t native_legacy_swap_timeouts;
extern "C" volatile uint64_t native_legacy_lowres_copies;
extern "C" volatile uint32_t native_legacy_lowres_scale;
extern "C" {
volatile uint64_t native_legacy_swap_timeouts=0;
volatile uint64_t native_legacy_lowres_copies=0;
volatile uint32_t native_legacy_lowres_scale=1;
}
// Display refresh tick (boot-arg sheng-vsync=<Hz>, 0 or absent: off). The original family sends the compositor's vsync message (type 5)
// through native_legacy_vsync_notify, the unchanged original sender, but only a platform subclass calls it from the panel's vblank and
// that subclass is not part of this port: without it the render server never saw a vsync. The GOP scanout has no vblank interrupt, so a
// work-loop timer stands in for it while at least one client has vsync notifications enabled. Events: 0 armed, 1 sent, 2 idle (no client),
// 3 late (deadline passed, cadence restarted), 4 started, 5 refresh properties reported at that rate.
extern "C" void native_legacy_vsync_notify(void *display,uint64_t timestamp,uint64_t continuousTime,uint64_t interval);
// The unchanged original setDisplayRefreshProperties: publishes IOMFBDisplayRefresh from slot 301 (getRefreshAttributes below).
extern "C" bool native_legacy_set_refresh_properties(void *display);
extern "C" void native_legacy_vsync_observed(unsigned event,unsigned hz);
extern "C" uint64_t mach_continuous_time(void);
// 32-bit BGRA, plain ('BGRA') or in Apple's lossless-compressed spelling ('&BGA', one plane): the GPU that renders the surface here writes plain rows
// either way (no compression is implemented), so the bytes are the same.
/* H762 FGRID: bounded read-only luminance-grid snapshots of THIS frame's copy.
 * side 's' = the mapped source IOSurface (what the compositor painted);
 * side 'd' = the scanout buffer read AFTER this copy's store barrier - GOP buffer
 * content only, NOT proof of the physical panel (boot UI may repaint it later).
 * Grid 20x27 cells, 3x3 sub-samples per cell; nibble = cell max luma >> 4; a
 * bright-cell bitmap (cell max >= 96) reports coverage so thin glyph strokes
 * count even when no lucky sample lands on them. Emits the first 12 copies per
 * side and every 128th afterwards, hard cap 48 lines per side. Plain BGRA only
 * (other layouts return without consuming the cap). No new mappings, no writes. */
static void native_legacy_fgrid(const volatile unsigned char *src,uint64_t srcLen,uint64_t srcStride,
                                const volatile unsigned char *dst,uint64_t dstLen,uint64_t dstStride,
                                uint32_t w,uint32_t h,uint32_t fmt,uint32_t seq,char side) {
    static unsigned seenS=0,seenD=0;
    if(fmt!=0x42475241u) return;
    if(w<200u||h<200u) return;
    unsigned &seen=(side=='s'?seenS:seenD);
    if(seen>=48u) return;                 /* cap counts EMITTED lines only (H762 bug: it counted gate rejections and shut the probe off before seq=128 could fire) */
    if(seen>=12u && (seq%128u)!=0u) return;
    ++seen;
    const volatile unsigned char *p=(side=='s')?src:dst;
    uint64_t len=(side=='s')?srcLen:dstLen;
    uint64_t stride=(side=='s')?srcStride:dstStride;
    if(!p||!stride||len<stride*(uint64_t)h) return;
    const unsigned GY=20,GX=27,SUB=3,TOT=GY*GX;
    uint64_t cellY=h/GY,cellX=w/GX;
    if(!cellY||!cellX) return;
    static const char hx[]="0123456789abcdef";
    char data[TOT+1]; unsigned char acc[(TOT+7)/8]={}; unsigned bright=0;
    for(unsigned cy=0;cy<GY;cy++) for(unsigned cx=0;cx<GX;cx++) {
        unsigned best=0;
        for(unsigned sy=0;sy<SUB;sy++) for(unsigned sx=0;sx<SUB;sx++) {
            uint64_t y=(uint64_t)cy*cellY+((uint64_t)sy*cellY)/SUB+cellY/(2*SUB);
            uint64_t x=(uint64_t)cx*cellX+((uint64_t)sx*cellX)/SUB+cellX/(2*SUB);
            if(y>=h||x>=w) continue;
            uint64_t off=y*stride+x*4;
            if(off+3>=len) continue;
            unsigned luma=(((unsigned)p[off+2])+(unsigned)p[off+1]+(unsigned)p[off])/3u; /* B,G,R */
            if(luma>best) best=luma;
        }
        unsigned idx=cy*GX+cx;
        data[idx]=hx[(best>>4)&0xfu];
        if(best>=96u){ acc[idx/8]|=(unsigned char)(1u<<(idx&7u)); ++bright; }
    }
    data[TOT]=0;
    char mask[(TOT+7)/8*2+1]; unsigned mp=0;
    for(unsigned b=0;b<(TOT+7)/8;b++){ mask[mp++]=hx[acc[b]>>4]; mask[mp++]=hx[acc[b]&0xfu]; }
    mask[mp]=0;
    IOLog("NATIVE_LEGACY_FGRID: seq=%u side=%c grid=%ux%u cell=%llux%llu bright=%u/%u data=%s mask=%s\n",
          seq,side,GY,GX,(unsigned long long)cellY,(unsigned long long)cellX,bright,TOT,data,mask);
}
static inline bool nativeBgra(uint32_t format,uint32_t planes) {
    return (format==0x42475241 && !planes) || (format==0x26424741 && planes<=1) ||
           (format==0x62336138 && planes==2);   // H274: 'b3a8', two-plane wide colour
}
class NativeLegacyDisplay;
static NativeLegacyDisplay *gTestDisplay;
// H315: set once the framebuffer is started, so the panic hook can paint without the registry.
static NativeLegacyDisplay *gPanicDisplay;
/* H625: who wrote the scanout, how often, at what time and over which rows.
 * A test block that disappears between runs needs an attributed writer rather
 * than a guess. The source audit leaves only four entry points besides the
 * test blit itself: the H343 progress bar, the H315 panic fill, the blank
 * screen fill and the swap copy. Each slot holds count, uptime seconds of the
 * last write, first row and last row. */
extern "C" { volatile uint64_t native_legacy_panel_writes[4][4]; }
/* H629: the H625 counters above only fire on the success path, so they answer
 * "did this writer finish a write" and nothing else. That matters because
 * progress() and panicPaint() stop at the PE_current_console convention check
 * on this platform, which fills the struct and returns false: their count stayed
 * zero whether the function was never called or was called and stopped there.
 * A second gap is that the diagnostic cell writers were not in the list at all.
 * These three counters are per writer: how often it was entered, how often it
 * stopped at a guard before writing, and how many pixels it actually wrote.
 * Writers: 0 progress, 1 panic fill, 2 blank fill, 3 swap copy, 4 2x2 pattern,
 * 5 slot cell, 6 USB cell, 7 heartbeat cell. The kernel text console is counted
 * where it writes, in video_console.c. */
/* The array lands in __DATA,__common, where the compiler chooses the
 * placement and the linker only guarantees the alignment the object file
 * records. With a constant writer index, clang folds the access into
 * "LDR xN, [page base, #lo12:_native_legacy_panel_activity]" and the linker
 * then rejects the symbol for not being 8-byte aligned. Keeping these three
 * helpers real noinline functions, and indexing from a row pointer, is the
 * shape panelWriteRecord below already has and links: the index stays in a
 * register, so no addend against the symbol ever reaches the link.
 * volatile counters: ++ and -- on a volatile object are deprecated and this
 * archive builds with -Werror, so every update is an explicit read and add. */
extern "C" { volatile uint64_t native_legacy_panel_activity[8][3]; }
__attribute__((noinline)) static void panelEnter(unsigned id) {
    volatile uint64_t *row = native_legacy_panel_activity[id];
    row[0] = row[0] + 1;
}
__attribute__((noinline)) static void panelEarly(unsigned id) {
    volatile uint64_t *row = native_legacy_panel_activity[id];
    row[1] = row[1] + 1;
}
__attribute__((noinline)) static void panelPixels(unsigned id, uint64_t n) {
    volatile uint64_t *row = native_legacy_panel_activity[id];
    row[2] = row[2] + n;
}
static void panelWriteRecord(unsigned id, uint32_t firstRow, uint32_t lastRow) {
    volatile uint64_t *entry = native_legacy_panel_writes[id];
    entry[0] = entry[0] + 1;
    entry[1] = mach_absolute_time() / 19200000000ull;
    entry[2] = firstRow;
    entry[3] = lastRow;
}

/* H904: the GOP mapping is slow device memory. Seven fixed workers plus the
 * submitting thread split the full frame into eight disjoint row ranges.
 * Semaphore counts preserve wakeups even if a worker has not yet blocked when
 * the next frame is dispatched. The submitting thread owns the lock, copies
 * one range itself, and waits for all seven workers before any source mapping
 * can be released. A 50 ms barrier timeout cancels unscheduled workers; once
 * all workers acknowledge, the unchanged serial copy is used as a safe full
 * frame fallback. */
namespace {
enum : uint32_t { kH904CopyWorkers = 7, kH904CopyChunks = 8 };
struct H904CopyJob {
    uintptr_t source;
    uintptr_t destination;
    uint64_t sourceBytes;
    uint64_t destinationBytes;
    uint64_t sourceStride;
    uint64_t destinationStride;
    uint32_t width;
    uint32_t height;
};
static H904CopyJob gH904CopyJob;
static semaphore_t gH904CopyWake[kH904CopyWorkers];
static semaphore_t gH904CopyDone;
static IOLock *gH904CopyLock;
static volatile uint32_t gH904CopyGeneration;
static volatile uint32_t gH904CopyCancelGeneration;
static volatile uint32_t gH904CopyRemaining;
static volatile uint32_t gH904CopyFailed;
static volatile uint32_t gH904CopyWorkersReady;
static volatile uint32_t gH904CopyPoolReady;
static volatile uint64_t gH904CopyCalls;
static volatile uint64_t gH904CopyParallelOk;
static volatile uint64_t gH904CopyTimeouts;
static volatile uint64_t gH904CopyFailures;
static volatile uint64_t gH904CopyTicks;
static volatile uint64_t gH904CopyMaxTicks;

static void h904CopyWorker(void *context, wait_result_t)
{
    const uint32_t index = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
    uint32_t seen = 0;
    thread_set_thread_name(current_thread(), "h904_fbcopy");
    __atomic_add_fetch(&gH904CopyWorkersReady, 1, __ATOMIC_RELEASE);
    for (;;) {
        if (semaphore_wait(gH904CopyWake[index - 1]) != KERN_SUCCESS) continue;
        const uint32_t generation = __atomic_load_n(&gH904CopyGeneration, __ATOMIC_ACQUIRE);
        if (generation == seen) continue;
        seen = generation;
        const H904CopyJob job = gH904CopyJob;
        bool ok = true;
        if (__atomic_load_n(&gH904CopyCancelGeneration, __ATOMIC_ACQUIRE) != generation) {
            const uint32_t firstRow = job.height * index / kH904CopyChunks;
            const uint32_t lastRow = job.height * (index + 1) / kH904CopyChunks;
            ok = native_legacy_copy_rows(reinterpret_cast<volatile void *>(job.destination),
                job.destinationBytes, job.destinationStride,
                reinterpret_cast<const void *>(job.source), job.sourceBytes,
                job.sourceStride, job.width, job.height, firstRow, lastRow) != 0;
        }
        if (!ok) __atomic_store_n(&gH904CopyFailed, 1, __ATOMIC_RELEASE);
        if (__atomic_fetch_sub(&gH904CopyRemaining, 1, __ATOMIC_ACQ_REL) == 1) {
            semaphore_signal(gH904CopyDone);
        }
    }
}

static void h904StartCopyWorkers()
{
    if (gH904CopyLock || gH904CopyPoolReady) return;
    gH904CopyLock = IOLockAlloc();
    if (!gH904CopyLock) return;
    if (semaphore_create(kernel_task, &gH904CopyDone, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) return;
    bool all = true;
    for (uint32_t index = 0; index < kH904CopyWorkers; ++index) {
        if (semaphore_create(kernel_task, &gH904CopyWake[index], SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) {
            all = false;
            break;
        }
        thread_t thread = nullptr;
        if (kernel_thread_start(h904CopyWorker,
                reinterpret_cast<void *>(static_cast<uintptr_t>(index + 1)), &thread) != KERN_SUCCESS) {
            all = false;
            break;
        }
        thread_deallocate(thread);
    }
    if (all) {
        __atomic_store_n(&gH904CopyPoolReady, 1, __ATOMIC_RELEASE);
        IOLog("NATIVE_H904_FBCOPY_WORKERS: workers=%u chunks=%u timeout_us=50000 fallback=serial\n",
              (unsigned)kH904CopyWorkers, (unsigned)kH904CopyChunks);
    }
}

static bool h904ParallelCopy(volatile void *destination, uint64_t destinationBytes,
    uint64_t destinationStride, const void *source, uint64_t sourceBytes,
    uint64_t sourceStride, uint32_t width, uint32_t height)
{
    if (!gH904CopyLock || !__atomic_load_n(&gH904CopyPoolReady, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&gH904CopyWorkersReady, __ATOMIC_ACQUIRE) != kH904CopyWorkers) return false;
    IOLockLock(gH904CopyLock);
    const uint64_t start = mach_absolute_time();
    __atomic_add_fetch(&gH904CopyCalls, 1, __ATOMIC_RELAXED);
    gH904CopyJob.source = reinterpret_cast<uintptr_t>(source);
    gH904CopyJob.destination = reinterpret_cast<uintptr_t>(destination);
    gH904CopyJob.sourceBytes = sourceBytes;
    gH904CopyJob.destinationBytes = destinationBytes;
    gH904CopyJob.sourceStride = sourceStride;
    gH904CopyJob.destinationStride = destinationStride;
    gH904CopyJob.width = width;
    gH904CopyJob.height = height;
    __atomic_store_n(&gH904CopyFailed, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gH904CopyRemaining, kH904CopyChunks, __ATOMIC_RELEASE);
    __atomic_store_n(&gH904CopyCancelGeneration, 0, __ATOMIC_RELEASE);
    const uint32_t generation = __atomic_add_fetch(&gH904CopyGeneration, 1, __ATOMIC_ACQ_REL);
    for (uint32_t index = 0; index < kH904CopyWorkers; ++index) semaphore_signal(gH904CopyWake[index]);

    const uint32_t firstRow = 0;
    const uint32_t lastRow = height / kH904CopyChunks;
    bool ok = native_legacy_copy_rows(destination, destinationBytes, destinationStride,
        source, sourceBytes, sourceStride, width, height, firstRow, lastRow) != 0;
    if (!ok) __atomic_store_n(&gH904CopyFailed, 1, __ATOMIC_RELEASE);
    if (__atomic_fetch_sub(&gH904CopyRemaining, 1, __ATOMIC_ACQ_REL) != 1) {
        mach_timespec_t timeout = {0, 50000000};
        bool timedOut = semaphore_timedwait(gH904CopyDone, timeout) == KERN_OPERATION_TIMED_OUT;
        if (timedOut) {
            __atomic_add_fetch(&gH904CopyTimeouts, 1, __ATOMIC_RELAXED);
            __atomic_store_n(&gH904CopyCancelGeneration, generation, __ATOMIC_RELEASE);
            while (__atomic_load_n(&gH904CopyRemaining, __ATOMIC_ACQUIRE)) {
                semaphore_wait(gH904CopyDone);
            }
        }
        if (timedOut ||
            __atomic_load_n(&gH904CopyFailed, __ATOMIC_ACQUIRE)) ok = false;
    }
    if (!ok) {
        __atomic_add_fetch(&gH904CopyFailures, 1, __ATOMIC_RELAXED);
        ok = native_legacy_copy_rows(destination, destinationBytes, destinationStride,
            source, sourceBytes, sourceStride, width, height, 0, height) != 0;
    } else {
        __atomic_add_fetch(&gH904CopyParallelOk, 1, __ATOMIC_RELAXED);
    }
    const uint64_t elapsed = mach_absolute_time() - start;
    __atomic_add_fetch(&gH904CopyTicks, elapsed, __ATOMIC_RELAXED);
    uint64_t old = __atomic_load_n(&gH904CopyMaxTicks, __ATOMIC_RELAXED);
    while (elapsed > old && !__atomic_compare_exchange_n(&gH904CopyMaxTicks, &old, elapsed,
        false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    IOLockUnlock(gH904CopyLock);
    return ok;
}
}

class NativeLegacyDisplay : public IOMobileFramebufferLegacy {
    OSDeclareDefaultStructors(NativeLegacyDisplay)
    IOMemoryMap *bootMapping=nullptr;
    uint32_t scanBudget=0;   /* H272w: the scans read the drawable's device memory at 0.24 MB/s (68 s/frame); opt in with sheng-fb-scan=N */
    void *shadow=nullptr;uint64_t shadowBytes=0;bool shadowValid=false;
    bool primary=false;
    bool logicalPM=false;
    bool transferred=false;
    bool havePresentedContent=false;
    uint64_t detailedFrames=0;
    uint32_t lowScale=1;
    uint64_t *lowRow=nullptr;
    uint32_t lowRowPixels=0;
    bool copyDoubled(volatile void *dst,uint64_t dstLength,uint64_t dstStride,const uint8_t *src,
                     uint64_t srcLength,uint64_t srcStride,uint32_t width,uint32_t height) {
        if(!lowRow || lowRowPixels<width || !height || srcStride<uint64_t(width)*4 ||
           dstStride<uint64_t(width)*8 ||
           srcStride*(height-1)+uint64_t(width)*4>srcLength ||
           dstStride*(2ull*height-1)+uint64_t(width)*8>dstLength)return false;
        volatile uint8_t *out=static_cast<volatile uint8_t *>(dst);
        for(uint32_t y=0;y<height;++y) {
            const uint32_t *in=reinterpret_cast<const uint32_t *>(src+uint64_t(y)*srcStride);
            for(uint32_t x=0;x<width;++x){const uint64_t v=in[x];lowRow[x]=v|v<<32;}
            for(unsigned r=0;r<2;++r) {
                volatile uint64_t *row=reinterpret_cast<volatile uint64_t *>(out+(2ull*y+r)*dstStride);
                for(uint32_t x=0;x<width;++x)row[x]=lowRow[x];
            }
        }
        return true;
    }
    // Every request the validator accepted and the family has not retired yet. A client may submit swap N+1 while swap N is still on the GPU
    // (int-131: swap 3 was validated during swap 2's GPU copy and one remembered pointer lost swap 2, which then never retired and left
    // every wait on it busy), so more than one can be pending.
    const OriginalLegacySwapRequest *validated[8]={};
    bool isValidated(const OriginalLegacySwapRequest *request) const {
        if(!request)return false;
        for(auto entry: validated)if(entry==request)return true;
        return false;
    }
    void removeValidated(const OriginalLegacySwapRequest *request) {for(auto &entry: validated)if(entry==request)entry=nullptr;}
    void addValidated(const OriginalLegacySwapRequest *request) {
        if(isValidated(request))return;
        for(auto &entry: validated)if(!entry){entry=request;return;}
        validated[0]=request;
    }
    const OriginalLegacySwapRequest *gpuRequest=nullptr;
    uint64_t gpuLength=0;
    bool gpuBypass=false;
    // The refresh tick runs on the family's work loop, the loop of the command gate that registers and removes the vsync clients, so the
    // client queue at +5592 never changes while the sender walks it.
    IOTimerEventSource *vsyncTimer=nullptr;
    uint64_t vsyncInterval=0,vsyncNext=0;
    unsigned vsyncHz=0;
    bool vsyncArmed=false;
    bool vsyncWanted() const {
        const void *head=nullptr;memcpy(&head,reinterpret_cast<const unsigned char *>(this)+5592,sizeof(head));return head;
    }
    // Selector 72's registration of a vsync client ends in kickSwapQueue (slot 290), which arms the tick; the tick stops by itself once
    // the last client is removed.
    // A client may register after the last swap without another kick. Poll
    // without sending vsync until that late registration arrives.
    void armVsync() {
        if(!vsyncTimer || vsyncArmed)return;
        if(!vsyncWanted()){vsyncArmed=true;vsyncTimer->setTimeoutMS(100);return;}
        vsyncArmed=true;vsyncNext=mach_absolute_time()+vsyncInterval;
        vsyncTimer->wakeAtTime(vsyncNext);native_legacy_vsync_observed(0,vsyncHz);
    }
    static void vsyncFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->vsyncTick();}
    // H345: the panel progress bar is driven by the display's own timer, not by the UFS watchdog:
    // it keeps repainting once a second whether or not the log path can write anything.
    IOTimerEventSource *progressTimer=nullptr;
    unsigned progressSeconds=0;
    static void progressFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->progressTick();}
    void progressTick() {
        if(!progressTimer)return;
        progressSeconds++;
        // H734b: positive 10s heartbeat with absolute retirement and vsync
        // counters - "no swap" stops being an absence of rows and becomes an
        // observed zero; arms/sent/idle separate unregistered, registered-
        // untriggered and triggered states on one line.
        if(progressSeconds%10==0){unsigned bh=0;unsigned long long bs=0,ba=0,bi=0;native_legacy_vsync_counts(&bh,&bs,&ba,&bi);/* H748: direct gate states from `this` (no inference layer): t=timer created, a=currently armed, w=client queue head non-null (vsyncWanted). The arms/sent/idle counters alone could not separate never-registered from registered-then-removed. */if(progressSeconds%30==0){native_smp_snapshot();}
         native_cpu_observe_here();IOLog("NATIVE_LEGACY: beat sec=%u retire=%u vsync hz=%u arms=%llu sent=%llu idle=%llu t=%u a=%u w=%u cpus=%u avail=%u seen=0x%x overlay=%u\n",progressSeconds,native_legacy_retirement_calls,bh,ba,bs,bi,vsyncTimer?1u:0u,vsyncArmed?1u:0u,vsyncWanted()?1u:0u,ml_get_cpu_count(),ml_get_cpu_number_type(CLUSTER_TYPE_SMP,true,true),native_cpu_seen_mask,native_overlay_retired);}
        if(progressSeconds%30==0){
            const uint64_t calls=__atomic_load_n(&gH904CopyCalls,__ATOMIC_RELAXED);
            const uint64_t ticks=__atomic_load_n(&gH904CopyTicks,__ATOMIC_RELAXED);
            const uint64_t maxTicks=__atomic_load_n(&gH904CopyMaxTicks,__ATOMIC_RELAXED);
            IOLog("NATIVE_H904_FBCOPY_AGG: calls=%llu parallel_ok=%llu timeouts=%llu failures=%llu workers_ready=%u pool_ready=%u avg_us=%llu max_us=%llu diagnostics_after=4/300\n",
                (unsigned long long)calls,
                (unsigned long long)__atomic_load_n(&gH904CopyParallelOk,__ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&gH904CopyTimeouts,__ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&gH904CopyFailures,__ATOMIC_RELAXED),
                (unsigned)__atomic_load_n(&gH904CopyWorkersReady,__ATOMIC_RELAXED),
                (unsigned)__atomic_load_n(&gH904CopyPoolReady,__ATOMIC_RELAXED),
                (unsigned long long)(calls ? ticks/calls/24ULL : 0),
                (unsigned long long)(maxTicks/24ULL));
        }
        progress(progressSeconds,900);
        progressTimer->wakeAtTime(mach_absolute_time()+19200000ULL);
    }
    void startProgress() {
        if(progressTimer||!bootMapping||!primary)return;
        IOWorkLoop *loop=getWorkLoop();
        if(!loop)return;
        IOTimerEventSource *timer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::progressFired);
        if(!timer)return;
        if(loop->addEventSource(timer)!=kIOReturnSuccess){timer->release();return;}
        progressTimer=timer;progressSeconds=0;
        timer->wakeAtTime(mach_absolute_time()+19200000ULL);
    }
    void vsyncTick() {
        vsyncArmed=false;
        if(!vsyncTimer)return;
        if(!vsyncWanted()){
            native_legacy_vsync_observed(2,vsyncHz);
            vsyncArmed=true;vsyncTimer->setTimeoutMS(100);return;
        }
        const uint64_t now=mach_absolute_time();
        native_legacy_vsync_notify(this,now,mach_continuous_time(),vsyncInterval);
        native_legacy_vsync_observed(1,vsyncHz);
        vsyncNext+=vsyncInterval;
        if(vsyncNext<=now){vsyncNext=now+vsyncInterval;native_legacy_vsync_observed(3,vsyncHz);}
        vsyncArmed=true;vsyncTimer->wakeAtTime(vsyncNext);
    }
    void startVsync() {
        unsigned hz=0;PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz));
        if(!hz || hz>240 || !primary || !bootMapping || vsyncTimer)return;
        IOWorkLoop *loop=getWorkLoop();
        if(!loop)return;
        IOTimerEventSource *timer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::vsyncFired);
        if(!timer)return;
        if(loop->addEventSource(timer)!=kIOReturnSuccess){timer->release();return;}
        nanoseconds_to_absolutetime(1000000000ull/hz,&vsyncInterval);
        vsyncHz=hz;vsyncTimer=timer;native_legacy_vsync_observed(4,hz);
        // A client may already have registered: arm under the gate, like the registration does.
        loop->runAction([](OSObject *owner,void *,void *,void *,void *)->IOReturn {
            static_cast<NativeLegacyDisplay *>(owner)->armVsync();return kIOReturnSuccess;
        },this);
    }
    void stopVsync() {
        if(!vsyncTimer)return;
        vsyncTimer->cancelTimeout();
        if(IOWorkLoop *loop=getWorkLoop())loop->removeEventSource(vsyncTimer);
        OSSafeReleaseNULL(vsyncTimer);vsyncArmed=false;
    }
public:
    // Called by the GPU client's completion (any thread): the swap is finished on the framebuffer's work loop.
    void gpuComplete(int status) {
        struct Args {NativeLegacyDisplay *display;int status;} args={this,status};
        IOWorkLoop *loop=getWorkLoop();
        auto action=[](OSObject *,void *a0,void *,void *,void *)->IOReturn {
            Args *a=static_cast<Args *>(a0);a->display->finishGpuSwap(a->status);return kIOReturnSuccess;
        };
        if(loop)loop->runAction(action,this,&args);else finishGpuSwap(status);
    }
    void free() override {
        if(lowRow){IOFree(lowRow,sizeof(uint64_t)*lowRowPixels);lowRow=nullptr;lowRowPixels=0;}
        stopVsync();if(logicalPM){PMstop();logicalPM=false;}primary=false;OSSafeReleaseNULL(bootMapping);IOMobileFramebufferLegacy::free();
    }
    void stop(IOService *provider) override {
        stopVsync();
        transferred=false;for(auto &entry: validated)entry=nullptr;gpuRequest=nullptr;
        if(logicalPM){PMstop();logicalPM=false;}
        primary=false;IOMobileFramebufferLegacy::stop(provider);OSSafeReleaseNULL(bootMapping);
    }
    // The panel is already lit by the firmware's GOP framebuffer, which is the one thing the original code's power-state word (display+5840,
    // the "powered" half of the state pair next to +5836) is meant to say; the platform subclass that normally writes it is not part of this
    // port, so without it the user client's wait (selector 6) answers kIOReturnBusy forever and the compositor never presents. This is the
    // original state setter (virtual 354, the one the original code calls with this same request shape) with only the powered word named.
    void announcePoweredByFirmware() {
        struct StateRequest {uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];} request={1,0,0,1,1,{}};
        typedef int (*Setter)(void *,StateRequest *,bool);
        Setter setter=reinterpret_cast<Setter *>(*reinterpret_cast<void **>(this))[354];
        setter(this,&request,false);
    }
    bool start(IOService *provider) override {
        // H143: proves the KernelConfigTable personality matched this nub
        // and that IOKit instantiated and started the framebuffer.
        native_boot_flags |= 0x4000000U;
        if(!startDisplay(provider))return false;
        gPanicDisplay=this;   // H315: the panic hook reaches the panel through this
        h904StartCopyWorkers();
        startVsync();return true;
    }
    // H343: a progress bar drawn straight into the scanout, independent of the log path.  The
    // watchdog calls this once a second, so how far the bar got is exactly how long the machine
    // lived, even when neither the ring nor the console can tell.
    void progress(unsigned step, unsigned total) {
        panelEnter(0);
        if(!bootMapping || !total) { panelEarly(0); return; }
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);
        if(!w||!h){ panelEarly(0); return; }
        PE_Video video={};
        if(!PE_current_console(&video)){ panelEarly(0); return; }
        if(video.v_baseAddr!=bootMapping->getPhysicalAddress()||video.v_depth!=32||video.v_rotate){ panelEarly(0); return; }
        uintptr_t base=(uintptr_t)bootMapping->getVirtualAddress();
        if(!base){ panelEarly(0); return; }
        volatile uint32_t *row=reinterpret_cast<volatile uint32_t *>(base);
        uint32_t words=video.v_rowBytes/4;
        if(words<w){ panelEarly(0); return; }
        uint32_t filled=(uint32_t)(((uint64_t)w*step)/total);
        if(filled>w)filled=w;
        for(unsigned y=0;y<6;y++) {
            volatile uint32_t *line=row+(uint64_t)y*words;
            for(uint32_t x=0;x<w;x++) line[x]=(x<filled)?0xffffffffU:0xff000000U;
        }
        __asm__ volatile("dsb sy":::"memory");
        panelPixels(0, 6ull * w);
        panelWriteRecord(0,0,5);   /* H625: the progress bar occupies rows 0..5 */
    }
    // H315: a dying machine gets one full-screen fill of the real scanout.  Nothing here takes a
    // lock, waits or retries: either the panel turns solid or the fill is skipped and the marker
    // block remains the only record.
    void panicPaint(uint32_t color) {
        panelEnter(1);
        if(!bootMapping) { panelEarly(1); return; }
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);
        if(!w||!h){ panelEarly(1); return; }
        PE_Video video={};
        if(!PE_current_console(&video)){ panelEarly(1); return; }
        if(video.v_baseAddr!=bootMapping->getPhysicalAddress()||video.v_depth!=32||video.v_rotate){ panelEarly(1); return; }
        if(video.v_width!=w*lowScale||video.v_height!=h*lowScale){ panelEarly(1); return; }
        if(!native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
            bootMapping->getLength(),video.v_rowBytes,w*lowScale,h*lowScale,color)){ panelEarly(1); return; }
        uintptr_t base=static_cast<uintptr_t>(bootMapping->getVirtualAddress());
        uintptr_t end=base+static_cast<uintptr_t>(video.v_rowBytes)*h*lowScale;
        for(uintptr_t a=base&~static_cast<uintptr_t>(63);a<end;a+=64)
            __asm__ volatile("dc civac, %0"::"r"(a):"memory");
        __asm__ volatile("dsb sy":::"memory");
        panelPixels(1, (uint64_t)w * h * lowScale * lowScale);
        panelWriteRecord(1,0,h*lowScale-1);   /* H625: a panic fill covers the whole panel */
    }

    int drawTestPattern() {
        panelEnter(4);
        native_h868_pattern_diag[2]=native_h868_pattern_diag[2]+1;
        if(!bootMapping) { native_h868_pattern_diag[3]=native_h868_pattern_diag[3]+1;native_h868_pattern_diag[8]=2;panelEarly(4); return 0; }
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);
        uint64_t bytes=bootMapping->getLength();
        native_h868_pattern_diag[9]=w;native_h868_pattern_diag[10]=h;native_h868_pattern_diag[12]=(uint32_t)bytes;
        if(!w || !h || !bytes || bytes<h*4){native_h868_pattern_diag[4]=native_h868_pattern_diag[4]+1;native_h868_pattern_diag[8]=3;return 0;}
        uint64_t stride=native_legacy_scanout[4];if(!stride)stride=bytes/((uint64_t)h*lowScale);native_h868_pattern_diag[11]=(uint32_t)stride;
        if(stride<w*4 || (stride&3)){native_h868_pattern_diag[5]=native_h868_pattern_diag[5]+1;native_h868_pattern_diag[8]=4;return 0;}
        volatile uint32_t *base=reinterpret_cast<volatile uint32_t *>(bootMapping->getVirtualAddress());
        if(!base){native_h868_pattern_diag[6]=native_h868_pattern_diag[6]+1;native_h868_pattern_diag[8]=5;return 0;}
        native_h868_pattern_diag[7]=native_h868_pattern_diag[7]+1;native_h868_pattern_diag[8]=0;
        // Top-right 2x2 color panel. The console can overwrite it, so the UFS
        // heartbeat redraws it every ten seconds.
        uint32_t panel=128;
        if(panel*2>w)panel=w/2;
        if(panel*2>h)panel=h/2;
        if(!panel)return 0;
        // No diagnostic cell uses pure black; cyan marks a paused disk sink.
        // The neutral cell is a
        // visible dark gray; backboardd uses a deep blue distinct from green.
        const uint32_t black=0xff404040U,red=0xffff0000U,green=0xff00ff00U,
                       blue=0xff0000ffU,deepblue=0xff0080ffU,yellow=0xffffff00U,
                       magenta=0xffff00ffU,orange=0xffff8000U,purple=0xff8000ffU,
                       white=0xffffffffU;
        auto fill=[&](uint32_t x0,uint32_t y0,uint32_t cw,uint32_t ch,uint32_t color) {
            uint64_t words=stride/4;
            for(uint32_t y=0;y<ch && y0+y<h;++y) {
                volatile uint32_t *row=base+(uint64_t)(y0+y)*words;
                for(uint32_t x=0;x<cw && x0+x<w;++x)row[x0+x]=color;
            }
        };
        // Top-left is the userland frontier, not just the display stage:
        // red none, yellow logd_helper, orange driverkitd, deep blue backboardd,
        // green SpringBoard. The panel's presence already proves the GOP
        // display backend is running.
        uint32_t stageColor=red;
        if(native_boot_flags&32)stageColor=purple;       // SpringBoard exited
        else if(native_boot_flags&64)stageColor=magenta; // backboardd exited
        else if((native_boot_flags&8) && (native_boot_flags&4))stageColor=white;
        else if(native_boot_flags&8)stageColor=green;
        else if(native_boot_flags&4)stageColor=deepblue;
        else if(native_boot_flags&2)stageColor=orange;
        else if(native_boot_flags&1)stageColor=yellow;
        uint32_t clientColor=black;
        if(native_legacy_client_calls) {
            const char *comm=native_legacy_client_comm;
            auto starts=[](const char *s,const char *p) {
                while(*p)if(*s++!=*p++)return false;
                return true;
            };
            if(starts(comm,"IOMFB_FDR"))clientColor=yellow;
            else if(starts(comm,"backboard"))clientColor=deepblue;
            else clientColor=magenta;
        } else if(native_boot_flags&1024) {
            clientColor=purple;      // backboardd queried IOMobile*, no match
        } else if(native_boot_flags&512) {
            clientColor=blue;        // backboardd queried IOMobile*, matched
        } else if(native_boot_flags&128) {
            clientColor=orange;     // backboardd queried some other IOKit class
        }
        uint32_t calls=native_legacy_client_calls;
        uint32_t callsColor=!calls?black:(calls<10?blue:(calls<100?green:orange));
        uint32_t progressColor=native_legacy_swap_validation_calls?purple:
                                (native_legacy_transfer_calls?white:black);
        uint32_t x0=w-2*panel,y0=0;
        /* H776: retired after the first presented frame - the four big cells
         * stop, everything else in this function keeps running. */
        if(!native_overlay_retired) {
        fill(x0,y0,panel,panel,stageColor);
        fill(x0+panel,y0,panel,panel,clientColor);
        fill(x0,y0+panel,panel,panel,callsColor);
        // Right-bottom is split: top half = swap/transfer, bottom half =
        // backboardd's IOKit matching state (not hidden by the FDR client).
        uint32_t ikColor=black;
        if(native_boot_flags&1024)ikColor=purple;
        else if(native_boot_flags&512)ikColor=blue;
        else if(native_boot_flags&128)ikColor=orange;
        fill(x0+panel,y0+panel,panel,panel/2,progressColor);
        fill(x0+panel,y0+panel+panel/2,panel,panel/2,ikColor);
        }
        static uint32_t blink;
        // The three 16x16 status cells sit at the top-left corner.
        // Left to right: CPU frequency, A540 accelerator, heartbeat.
        fill(40,0,16,16,(blink++&1)?white:orange);
        // A540 accelerator probe state: black not attempted, green published,
        // red IOGPUFamily/start/attach failure.
        uint32_t accelColor=black;
        if(native_a540_accel_state==6)accelColor=green;
        else if(native_a540_accel_state)accelColor=red;
        fill(20,0,16,16,accelColor);
        // CPU frequency observation: gray not run, red low/disabled,
        // green normal (>=1 GHz), purple OSM map failure.
        uint32_t cpuColor=black;
        if(native_cpu_freq_state==2)cpuColor=green;
        else if(native_cpu_freq_state==1)cpuColor=red;
        else if(native_cpu_freq_state==3)cpuColor=purple;
        else if(native_cpu_freq_state==4)cpuColor=orange;
        else if(native_cpu_freq_state==5)cpuColor=blue;
        else if(native_cpu_freq_state==6)cpuColor=0xff808080U;   // H213: OSM not readable
        fill(0,0,16,16,cpuColor);
        // H103 slot writer: green/white pulse while writes succeed, yellow
        // when writes stop or fail, blue while the window is not ready.
        uint32_t slotColor=red;
        if(native_h103_slot_state==3)slotColor=blue;
        else if(native_h103_slot_state==1)slotColor=yellow;
        else if(native_h103_slot_state==2)slotColor=green;
        else if(native_h103_slot_state==4)slotColor=white;
        else if(native_h103_slot_state==5)slotColor=0xff00ffffU;  // H410: disk sink paused, USB healthy
        fill(60,0,16,16,slotColor);
        // H410: fifth status cell, USB CDC live-log link/transfer state.
        drawUsbCell();
        __asm__ volatile("dsb oshst" ::: "memory");
        /* Four 128x128 cells (two half-height ones make one whole) and four 16x16
         * status cells. The USB cell is counted as its own writer. */
        panelPixels(4, 4ull * panel * panel + 4ull * 16 * 16);
        return 1;
    }
    void drawSlotCell() {
        panelEnter(5);
        if(!bootMapping){ panelEarly(5); return; }
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);
        uint64_t bytes=bootMapping->getLength();
        if(!w || !h || bytes<h*4)return;
        uint64_t stride=native_legacy_scanout[4];if(!stride)stride=bytes/((uint64_t)h*lowScale);if(stride<w*lowScale*4 || (stride&3))return;
        volatile uint32_t *base=reinterpret_cast<volatile uint32_t *>(bootMapping->getVirtualAddress());
        if(!base)return;
        uint32_t color=0xffff0000U;
        if(native_h103_slot_state==3)color=0xff0000ffU;
        else if(native_h103_slot_state==1)color=0xffffff00U;
        else if(native_h103_slot_state==2)color=0xff00ff00U;
        else if(native_h103_slot_state==4)color=0xffffffffU;
        else if(native_h103_slot_state==5)color=0xff00ffffU;  // H410: paused, USB healthy
        uint64_t words=stride/4;
        for(uint32_t y=0;y<16 && y<h;++y) {
            volatile uint32_t *row=base+(uint64_t)y*words;
            for(uint32_t x=60;x<76 && x<w;++x)row[x]=color;
        }
        __asm__ volatile("dsb oshst" ::: "memory");
    }
    // H410: fifth 16x16 status cell at (80,0), immediately after the original
    // four. Gray: USB driver not started; yellow: started but the host has not
    // configured the CDC data endpoints; green: connected and idle; green/white:
    // Bulk-IN log frames are completing. The alternation runs at the existing
    // ~1 Hz panel repaint cadence (bounded, no extra timer); the driver's
    // 500 ms activity window returns the cell to solid green after the last
    // successful completion.
    void drawUsbCell() {
        panelEnter(6);
        if(!bootMapping){ panelEarly(6); return; }
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);
        uint64_t bytes=bootMapping->getLength();
        if(!w || !h || bytes<h*4)return;
        uint64_t stride=native_legacy_scanout[4];if(!stride)stride=bytes/((uint64_t)h*lowScale);if(stride<w*lowScale*4 || (stride&3))return;
        volatile uint32_t *base=reinterpret_cast<volatile uint32_t *>(bootMapping->getVirtualAddress());
        if(!base)return;
        uint32_t color=0xff404040U;                          // not started
        if(native_usb_status_started) {
            if(!native_usb_status_connected)color=0xffffff00U;   // started, not connected
            else if(native_usb_status_active) {
                static uint32_t usbBlink;
                color=(usbBlink++&1U)?0xffffffffU:0xff00ff00U;  // transfer: white/green
            } else color=0xff00ff00U;                            // connected idle: green
        }
        uint64_t words=stride/4;
        for(uint32_t y=0;y<16 && y<h;++y) {
            volatile uint32_t *row=base+(uint64_t)y*words;
            for(uint32_t x=80;x<96 && x<w;++x)row[x]=color;
        }
        __asm__ volatile("dsb oshst" ::: "memory");
    }
    // H108: independent heartbeat. Paint only the 16x16 cell at (40,0) so a
    // 1 Hz driver can prove the kernel is alive without a full 2x2 redraw and
    // without touching any lock the display family may hold during a client
    // swap. The framebuffer mapping is uncached device memory.
    void drawHeartbeatCell() {
        panelEnter(7);
        if(!bootMapping){ panelEarly(7); return; }
        uint32_t w=0,h=0;getDisplayDimensions(&w,&h);
        uint64_t bytes=bootMapping->getLength();
        if(!w || !h || bytes<h*4)return;
        uint64_t stride=native_legacy_scanout[4];if(!stride)stride=bytes/((uint64_t)h*lowScale);if(stride<w*lowScale*4 || (stride&3))return;
        volatile uint32_t *base=reinterpret_cast<volatile uint32_t *>(bootMapping->getVirtualAddress());
        if(!base)return;
        static uint32_t on;
        uint32_t color=(on++&1)?0xffffffffU:0xffff8000U;
        uint64_t words=stride/4;
        for(uint32_t y=0;y<16 && y<h;++y) {
            volatile uint32_t *row=base+(uint64_t)y*words;
            for(uint32_t x=40;x<56 && x<w;++x)row[x]=color;
        }
        // H210: repaint the CPU frequency cell from the state sheng_cpufreq_tick()
        // just refreshed. Same palette as drawStatusCells(): red below 1 GHz or
        // no enabled cluster, green at or above 1 GHz.
        uint32_t cpuColor=0xff404040U;
        if(native_cpu_freq_state==2)cpuColor=0xff00ff00U;
        else if(native_cpu_freq_state==1)cpuColor=0xffff0000U;
        else if(native_cpu_freq_state==3)cpuColor=0xff8000ffU;
        else if(native_cpu_freq_state==4)cpuColor=0xffff8000U;
        else if(native_cpu_freq_state==5)cpuColor=0xff0000ffU;
        // H213: OSM not readable/uninitialised (no enabled cluster) is unknown, not slow.
        else if(native_cpu_freq_state==6)cpuColor=0xff808080U;
        for(uint32_t y=0;y<16 && y<h;++y) {
            volatile uint32_t *row=base+(uint64_t)y*words;
            for(uint32_t x=0;x<16 && x<w;++x)row[x]=cpuColor;
        }
        drawSlotCell();
        drawUsbCell();
        __asm__ volatile("dsb oshst" ::: "memory");
    }
    bool startDisplay(IOService *provider) {
        native_h868_start_diag[0]=native_h868_start_diag[0]+1;
        IOLog("NATIVE_LEGACY: startDisplay provider=%p\n",provider);
        bool baseStarted=IOMobileFramebufferLegacy::start(provider);
        native_h868_start_diag[1]=baseStarted?1:2;
        if(!baseStarted){native_h868_start_diag[10]=1;native_h868_start_diag[11]=1;IOLog("NATIVE_H868_START: stage=base ok=0 final=failed\n");return false;}
        gTestDisplay=this;
        IOLog("NATIVE_LEGACY: base start ok primary=%u mapping=%p\n",primary,bootMapping);
        startProgress();
        if(primary && bootMapping)announcePoweredByFirmware();
        unsigned enabled=0;
        if(!PE_parse_boot_argn("offline-legacy-pm",&enabled,sizeof(enabled)))
            (void)PE_parse_boot_argn("-lpm",&enabled,sizeof(enabled));
        native_h868_start_diag[2]=enabled;
        if(!enabled){native_h868_start_diag[10]=2;IOLog("NATIVE_H868_START: stage=done enabled=0 base=1 final=feature_off\n");return true;}
        unsigned phase=0;
        if(!PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase)))
            (void)PE_parse_boot_argn("lp",&phase,sizeof(phase));
        native_h868_start_diag[3]=phase;
        native_h868_start_diag[4]=provider?1:0;native_h868_start_diag[5]=bootMapping?1:0;native_h868_start_diag[6]=primary?1:0;
        unsigned reason=(enabled!=1?1u:0u)|(phase!=4?2u:0u)|(!provider?4u:0u)|(!bootMapping?8u:0u)|(!primary?16u:0u);
        native_h868_start_diag[11]=reason;
        IOLog("NATIVE_H868_START: stage=args enabled=%u phase=%u provider=%u mapping=%u primary=%u reason=0x%x\n",enabled,phase,provider?1u:0u,bootMapping?1u:0u,primary?1u:0u,reason);
        if(reason) {
            native_h868_start_diag[10]=3;
            IOLog("NATIVE_H868_START: stage=rejected reason=0x%x\n",reason);
            native_legacy_pm_observed(1,kIOReturnNotReady,0);IOMobileFramebufferLegacy::stop(provider);return false;
        }
        // Actual IOKit PM lifecycle for logical scanout scheduling only. GOP
        // provides no panel power switch: neither state advertises physical
        // power output, power control or a hardware power transition.
        static IOPMPowerState states[2]={};
        states[0].version=states[1].version=1;
        states[1].capabilityFlags=kIOPMDeviceUsable;
        PMinit();logicalPM=initialized;native_h868_start_diag[7]=logicalPM?1:2;
        IOLog("NATIVE_H868_START: stage=pm_init logical=%u\n",logicalPM?1u:0u);
        if(!logicalPM){native_h868_start_diag[10]=4;native_h868_start_diag[11]|=32u;IOLog("NATIVE_H868_START: stage=pm_init result=failed\n");native_legacy_pm_observed(1,kIOReturnNotReady,0);IOMobileFramebufferLegacy::stop(provider);return false;}
        provider->joinPMtree(this);
        IOReturn status=registerPowerDriver(this,states,2);native_h868_start_diag[8]=(uint32_t)status;native_legacy_pm_observed(1,status,0);
        IOLog("NATIVE_H868_START: stage=register status=0x%x\n",(unsigned)status);
        if(status==kIOReturnSuccess){status=changePowerStateToPriv(1);native_h868_start_diag[9]=(uint32_t)status;native_legacy_pm_observed(2,status,1);IOLog("NATIVE_H868_START: stage=change status=0x%x\n",(unsigned)status);}
        else native_h868_start_diag[9]=0xffffffffu;
        if(status!=kIOReturnSuccess){native_h868_start_diag[10]=5;native_h868_start_diag[11]|=64u;IOLog("NATIVE_H868_START: stage=rejected pm_status=0x%x\n",(unsigned)status);PMstop();logicalPM=false;IOMobileFramebufferLegacy::stop(provider);return false;}
        native_h868_start_diag[10]=6;IOLog("NATIVE_H868_START: stage=ready final=success\n");
        return true;
    }
    IOReturn setPowerState(unsigned long ordinal,IOService *device) override {
        if(!logicalPM)return IOMobileFramebufferLegacy::setPowerState(ordinal,device);
        if(ordinal>1 || !bootMapping){native_legacy_pm_observed(3,kIOReturnUnsupported,ordinal);return kIOReturnUnsupported;}
        native_legacy_pm_observed(3,kIOReturnSuccess,ordinal);
        IOReturn status=IOMobileFramebufferLegacy::setPowerState(ordinal,device);
        native_legacy_pm_observed(4,status,ordinal);return status;
    }
    // The explicit offline system-client experiment publishes only the real
    // GOP mode. Unknown backend calls retain their stop-with-caller guards.
    void registerService(IOOptionBits options=0) override {
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-register",&enabled,sizeof(enabled));
        if(enabled!=1)native_legacy_backend_guard(84,this,__builtin_return_address(0));
        // Nothing in the family publishes IOMFBDisplayRefresh (its platform subclass does), and without it the render server keeps its own
        // 1/60 s heartbeat (int-210: refresh=0). Publish it before any client can find the display, only when sheng-vsync asks for more.
        unsigned hz=0;PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz));
        IOLog("NATIVE_LEGACY: vsync bootarg hz=%u primary=%d\n",hz,primary?1:0);
        /* H750: publish at 60 too.  H749 ground truth: with sheng-vsync=60 the service XML never gained
 * IOMFBDisplayRefresh (full dump at stamp 368), CAWindowServerDisplay keeps all seven timing ivars zero
 * (G60+H748), and selector 72 never arrives — the "render server falls back to its own 1/60 heartbeat"
 * assumption of int-210 does not hold on this port.  Same bound original setDisplayRefreshProperties,
 * only the hz condition opens; >60 and <60 behavior unchanged. */
        if(primary && hz>=60 && hz<=240)native_legacy_set_refresh_properties(this);
        // H899: CoreBrightness requires AppleARMBacklight conformance and
        // IODisplayParameters in addition to backlight-control. Publish the
        // companion service first, or keep the old unpaired flag as a fallback
        // so the display remains discoverable if construction fails.
        if(!nativeLegacyPublishBacklight()) setProperty("backlight-control",kOSBooleanTrue);
        IOService::registerService(options);native_legacy_registration_observed(this);
        native_boot_flags |= 0x8000000U;
        // H141: the UFS probe cannot find this service by class name even though
        // it registers, so prove the local view: state, IOClass, provider and a
        // self lookup under the three names backboardd or the family may use.
        {
            IOService *prov=getProvider();
            OSString *ioClass=OSDynamicCast(OSString,getProperty("IOClass"));
            IOLog("NATIVE_LEGACY: self inactive=%d ioclass=%s provider=%s\n",
                  isInactive()?1:0,
                  ioClass?ioClass->getCStringNoCopy():"-",
                  prov?prov->getMetaClass()->getClassName():"-");
            // H340: this loop called IOService::copyMatchingService() from inside the driver's
            // own registration path.  That waits for the registry lock the matcher already holds,
            // so the boot stopped after the first two names printed.  The service is registered
            // and published; the self lookup was only an H141 diagnostic and is gone.
        }
    }
    // H142: the KernelConfigTable personality asks the driver whether it
    // takes this nub.  Accept only a provider that carries our GOP device
    // memory, so the inherited Apple checks cannot veto the service.
    IOService *probe(IOService *provider, SInt32 *score) override {
        if(!provider || !provider->getDeviceMemoryCount())return nullptr;
        if(score)*score=1000;
        return this;
    }
    bool isMainDisplay() override {return primary;}
    // The render server paces its display timer by the minimum refresh interval in IOMFBDisplayRefresh (int-209: no vsync client ever
    // registered, frames came every 16.7 ms), and the generic slot 301 fixes it at 1/60 s. With sheng-vsync=<Hz> it reports the panel's
    // own rate instead; the maximum interval and the step keep the original values. Words in 32.32 seconds, then their mach times.
    bool getRefreshAttributes(uint64_t *words,bool fixed) override {
        if(!IOMobileFramebufferLegacy::getRefreshAttributes(words,fixed) || !words)return false;
        unsigned hz=0;PE_parse_boot_argn("sheng-vsync",&hz,sizeof(hz));
        if(hz<=60 || hz>240)return true;
        const uint64_t interval=(1ull<<32)/hz;
        uint64_t machTime=0;nanoseconds_to_absolutetime(interval*1000000000ull>>32,&machTime);
        words[0]=interval;words[1]=machTime;
        if(fixed){words[2]=interval;words[3]=machTime;}
        native_legacy_vsync_observed(5,hz);
        return true;
    }
    // A swap the client submitted while the previous one was still on its way (transferred) is not kicked by the family again: without the
    // re-kick after each retirement it waited for the next submission (int-143: every offer came one frame late, a still screen showed the
    // previous frame until the user touched it again). A retirement inside a kick only asks the running kick to loop.
    bool kicking=false,rekick=false;
    void kickSwapQueue() override {
        if(gSwapTrace<64){gSwapTrace=gSwapTrace+1;IOLog("NATIVE_LEGACY_SWAP: kick transferred=%u pending=%u\n",transferred?1u:0u,pendingSwapRequest()?1u:0u);}
        armVsync();
        if(kicking){rekick=true;return;}
        kicking=true;
        do {
            rekick=false;
            kickOnce();
            gpuBypass=false;
        } while(rekick && !transferred);
        kicking=false;
    }
    void kickOnce() {
        uint64_t tEntry,tDescriptor,tMap;uint64_t tLayout,tScan;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(tEntry));
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-transfer",&enabled,sizeof(enabled));
        if(enabled!=1 || transferred || !logicalPM || !bootMapping || !primary) {
            if(gSwapTrace<64){gSwapTrace=gSwapTrace+1;IOLog("NATIVE_LEGACY_SWAP: skip en=%u tr=%u pm=%u map=%u pri=%u\n",
                enabled,transferred?1u:0u,logicalPM?1u:0u,bootMapping?1u:0u,primary?1u:0u);}
            return;
        }
        const OriginalLegacySwapRequest *request=pendingSwapRequest();
        if(!request || !isValidated(request)) {
            if(gSwapTrace<64){gSwapTrace=gSwapTrace+1;IOLog("NATIVE_LEGACY_SWAP: skip req=%u valid=%u\n",
                request?1u:0u,(request && isValidated(request))?1u:0u);}
            return;
        }
        // This bounded first-frame transfer preserves the original queue's
        // resource ownership. Separately gated retirement follows the copy;
        // neither path signals a hardware fence, announces a vblank or
        // claims general producer synchronization.
        // The owned GPU instrument completes its work before submission.
        // The separate original software-renderer experiment uses completed
        // synchronous CPU surfaces, with no GPU or display fence fabricated.
        OSObject *surface=nullptr;
        memcpy(&surface,reinterpret_cast<const unsigned char *>(request)+2624,sizeof(surface));
        {const bool blankNow=(surface==nullptr);
         static bool prevBlank=true;
         if(blankNow!=prevBlank){prevBlank=blankNow;IOLog("NATIVE_LEGACY: PATH seq=%u has_surface=%u at_us=%llu\n",native_legacy_swap_seq(),blankNow?0u:1u,(unsigned long long)native_legacy_probe_now_us());}}
        if(!surface) {
            unsigned holdLastFrame=0;
            PE_parse_boot_argn("-k",&holdLastFrame,sizeof(holdLastFrame));
            if(holdLastFrame==1 && havePresentedContent) {
                static unsigned holdTrace=0;
                if(holdTrace<8) {
                    ++holdTrace;
                    IOLog("NATIVE_H881_NULL_HOLD: seq=%u decision=keep_last at_us=%llu\n",
                        native_legacy_swap_seq(),(unsigned long long)native_legacy_probe_now_us());
                }
                transferred=true;
                native_legacy_transfer_observed(kIOReturnSuccess,request,0);
                finishTransfer(request);
                return;
            }
            panelEnter(2);
            // Validated blank swap (all layers disabled over black): solid-fill the actual GOP.
            PE_Video blank={};
            uint32_t bw=0,bh=0;getDisplayDimensions(&bw,&bh);
            uint64_t blankLength=(uint64_t)bw*bh*4*lowScale*lowScale;
            if(PE_current_console(&blank) || blank.v_baseAddr!=bootMapping->getPhysicalAddress() ||
               blank.v_width!=bw*lowScale || blank.v_height!=bh*lowScale || blank.v_depth!=32 || blank.v_rotate ||
               !native_legacy_surface_bounds(bw*lowScale,bh*lowScale,blank.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {
                { panelEarly(2); native_legacy_transfer_observed(kIOReturnNotReady,request,0); return; }
            }
            if(!native_legacy_prepare_scanout()) {panelEarly(2); native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            if(!native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),blank.v_rowBytes,bw*lowScale,bh*lowScale,0xff000000U)) {
                native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            panelPixels(2, (uint64_t)bw * bh * lowScale * lowScale);
            panelWriteRecord(2,0,bh*lowScale-1);   /* H625: blank-screen fill */
            shadowValid=false;
            transferred=true;
            native_legacy_frame_observed(1,0,0,0,0,0);
            {const uint32_t colors[4]={0xff000000U,0,0,0};const uint64_t counts[4]={(uint64_t)bw*bh*lowScale*lowScale,0,0,0};native_legacy_frame_colors_observed(colors,counts,0);}
            native_legacy_transfer_observed(kIOReturnSuccess,request,blankLength);
            finishTransfer(request);
            return;
        }
        panelEnter(3);
        uint64_t kickStart;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(kickStart));
        if(!surface->metaCast("IOSurface"))return;
        IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
        __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(tDescriptor));
        PE_Video video={};
        uint32_t displayWidth=0,displayHeight=0;getDisplayDimensions(&displayWidth,&displayHeight);
        uint32_t requestWidth=0,requestHeight=0;
        memcpy(&requestWidth,reinterpret_cast<const unsigned char *>(request)+816,4);
        memcpy(&requestHeight,reinterpret_cast<const unsigned char *>(request)+820,4);
        const uint32_t surfaceWidth=native_legacy_surface_width(surface);
        const uint32_t surfaceHeight=native_legacy_surface_height(surface);
        /* H897: a full-screen request may retain logical or physical coordinates
         * after the driver advertises half-sized dimensions. Choose the copy
         * geometry from the IOSurface itself so a logical producer still takes
         * the low-resolution path and a physical producer is copied natively. */
        const bool physicalSurface=lowScale==2 &&
            surfaceWidth>=displayWidth*lowScale && surfaceHeight>=displayHeight*lowScale;
        const uint32_t copyScale=physicalSurface?1u:lowScale;
        const uint32_t width=physicalSurface?displayWidth*lowScale:displayWidth;
        const uint32_t height=physicalSurface?displayHeight*lowScale:displayHeight;
        uint64_t length=(uint64_t)width*height*4;
        uint32_t sourceFormat=native_legacy_surface_format(surface);
        uint64_t sourceStride=native_legacy_surface_bytestride(width,sourceFormat,
            native_legacy_surface_stride(surface));
        uint64_t allocation=native_legacy_surface_allocation(surface);
        {static unsigned modeTrace;const unsigned trace=__atomic_add_fetch(&modeTrace,1,__ATOMIC_RELAXED);
         if(trace<8)IOLog("NATIVE_H897_SWAP_MODE: request=%ux%u logical=%ux%u physical=%ux%u surface=%ux%u copy_scale=%u\n",
            requestWidth,requestHeight,displayWidth,displayHeight,displayWidth*lowScale,displayHeight*lowScale,
            surfaceWidth,surfaceHeight,copyScale);}
        if(!memory || !memory->metaCast("IOMemoryDescriptor") || !native_legacy_surface_bounds(width,height,sourceStride,allocation,memory->getLength()) ||
           surfaceWidth<width || surfaceHeight<height ||
           !nativeBgra(native_legacy_surface_format(surface),native_legacy_surface_planes(surface)) ||
           PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() ||
           video.v_width!=displayWidth*lowScale || video.v_height!=displayHeight*lowScale || video.v_depth!=32 || video.v_rotate ||
           !native_legacy_surface_bounds(displayWidth*lowScale,displayHeight*lowScale,video.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {
            native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
        }
        // The diagnostic renderer repaints the page over the scanout until it is told the system owns the display; the GPU path needs that as much
        // as the CPU copy (int-093: accepted swaps were GPU-copied under a page that kept drawing).
        if(!gpuBypass) {
            if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
        }
        if(copyScale==1 && !gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height)) {
            // The GPU writes the scanout memory behind the CPU's back: the differential copy's picture of it is stale from now on.
            native_legacy_swap_stage(1);
            shadowValid=false;gpuRequest=request;gpuLength=length;transferred=true;return;
        }
        IOMemoryMap *source=memory->map(kIOMapAnywhere|kIOMapReadOnly);
        __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(tMap));
        if(!source || !source->getVirtualAddress() || source->getLength()<allocation) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNoMemory,request,0);return;
        }
        if(copyScale==1 && !native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
            bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
            source->getLength(),sourceStride,width,height)) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
        }
        if(copyScale!=1 && (!native_legacy_surface_bounds(width,height,sourceStride,source->getLength(),source->getLength()) ||
            !native_legacy_surface_bounds(width*copyScale,height*copyScale,video.v_rowBytes,bootMapping->getLength(),bootMapping->getLength()))) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
        }
        __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(tLayout));
        // The two content scans read every pixel again; they only describe the first frames (the probe keeps 32).
        {static bool scanArgRead;if(!scanArgRead){scanArgRead=true;unsigned v=0;PE_parse_boot_argn("sheng-fb-scan",&v,sizeof v);if(v)scanBudget=v;}}
        bool capturePair=false;
        if(scanBudget) {
            --scanBudget;
            uint64_t scan[5];
            if(native_legacy_frame_scan(reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,scan)) {
                native_legacy_frame_observed(0,scan[0],scan[1],scan[2],scan[3],scan[4]);
                capturePair=copyScale==1;
            }
            uint32_t colors[4];uint64_t counts[4],other=0;
            if(native_legacy_frame_colors(reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height,colors,counts,&other))
                native_legacy_frame_colors_observed(colors,counts,other);
        }
        __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(tScan));
        struct H874TargetSample { uint32_t x,y,sourceBefore,targetBefore,targetAfter; };
        static const uint32_t h874Coordinates[][2]={{540,18},{961,17},{10,10},{540,960},{540,1890},{1079,1919}};
        H874TargetSample h874Samples[sizeof(h874Coordinates)/sizeof(h874Coordinates[0])]={};
        uint32_t h874SampleCount=0;
        volatile unsigned long long h874VcBefore[4]={};
        if(!native_legacy_prepare_scanout()) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
        }
        const uint64_t diagnosticFrame=++detailedFrames;
        const bool detailedDiagnostics=diagnosticFrame<=4 || (diagnosticFrame%300)==0;
        uint64_t copyStart;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyStart));
        if(capturePair && copyScale==1) {
            const volatile uint8_t *sva=reinterpret_cast<const volatile uint8_t *>(source->getVirtualAddress());
            const volatile uint8_t *dva=reinterpret_cast<const volatile uint8_t *>(bootMapping->getVirtualAddress());
            for(uint32_t i=0;i<sizeof(h874Coordinates)/sizeof(h874Coordinates[0]);++i) {
                const uint32_t x=h874Coordinates[i][0],y=h874Coordinates[i][1];
                if(x>=width || y>=height)continue;
                const uint64_t so=(uint64_t)y*sourceStride+(uint64_t)x*4;
                const uint64_t dto=(uint64_t)y*video.v_rowBytes+(uint64_t)x*4;
                H874TargetSample &sample=h874Samples[h874SampleCount++];
                sample.x=x;sample.y=y;
                sample.sourceBefore=*reinterpret_cast<const volatile uint32_t *>(sva+so);
                sample.targetBefore=*reinterpret_cast<const volatile uint32_t *>(dva+dto);
            }
            for(uint32_t i=0;i<4;++i)h874VcBefore[i]=video_console_panel_counts[12+i];
        }
        uint64_t stored=UINT64_MAX;
        if(copyScale==2) {
            shadowValid=false;
            if(!copyDoubled(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const uint8_t *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            stored=length*copyScale*copyScale;
            native_legacy_lowres_copies=native_legacy_lowres_copies+1;
        } else {
            // Store only what changed since the previous frame (the scanout memory is slow device memory).
            uint64_t need=(uint64_t)width*height*4;
            // Differential copy is opt-in (sheng-fb-diff=1): on hardware it reads the whole source every frame and was not faster
            // than the plain copy (143-285 ms per swap either way), and the first boots with it were followed by an unresponsive
            // lock screen that disappeared with the plain copy (int-005).
            static int diffOff=-1;
            if(diffOff<0){unsigned v=0;PE_parse_boot_argn("sheng-fb-diff",&v,sizeof v);diffOff=(v!=1);}
            if(!diffOff && !shadow && need<=(64ull<<20)){shadow=IOMallocAligned((vm_size_t)need,16384);if(shadow){shadowBytes=need;shadowValid=false;}}
            if(!diffOff && shadow && shadowBytes>=need)
                stored=native_legacy_copy_diff(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                    bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                    source->getLength(),sourceStride,width,height,shadow,shadowValid);
            if(stored!=UINT64_MAX)shadowValid=true;
        }
        if(stored==UINT64_MAX) {
            shadowValid=false;
            if(!h904ParallelCopy(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                    bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                    source->getLength(),sourceStride,width,height)) {
                if(!native_legacy_copy_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                    bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                    source->getLength(),sourceStride,width,height)) {
                    OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
                }
            }
            stored=length;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if(capturePair && copyScale==1) {
            const volatile uint8_t *sva=reinterpret_cast<const volatile uint8_t *>(source->getVirtualAddress());
            const volatile uint8_t *dva=reinterpret_cast<const volatile uint8_t *>(bootMapping->getVirtualAddress());
            for(uint32_t i=0;i<h874SampleCount;++i) {
                H874TargetSample &sample=h874Samples[i];
                const uint64_t dto=(uint64_t)sample.y*video.v_rowBytes+(uint64_t)sample.x*4;
                sample.targetAfter=*reinterpret_cast<const volatile uint32_t *>(dva+dto);
            }
            IOLog("NATIVE_H874_TARGET_PROBE: phys=0x%llx len=%llu map_options=0x%x vbase=0x%llx source_stride=%llu target_stride=%llu vc_handover_before=%llu/%llu/%llu/%llu vc_after=%llu/%llu/%llu/%llu samples=%u\n",
                (unsigned long long)bootMapping->getPhysicalAddress(),
                (unsigned long long)bootMapping->getLength(),(unsigned)bootMapping->getMapOptions(),
                (unsigned long long)(uintptr_t)bootMapping->getVirtualAddress(),
                (unsigned long long)sourceStride,(unsigned long long)video.v_rowBytes,
                h874VcBefore[0],h874VcBefore[1],h874VcBefore[2],h874VcBefore[3],
                video_console_panel_counts[12],video_console_panel_counts[13],
                video_console_panel_counts[14],video_console_panel_counts[15],h874SampleCount);
            for(uint32_t i=0;i<h874SampleCount;++i) {
                H874TargetSample &sample=h874Samples[i];
                const uint64_t so=(uint64_t)sample.y*sourceStride+(uint64_t)sample.x*4;
                IOLog("NATIVE_H874_TARGET_POINT: i=%u x=%u y=%u source=0x%08x before=0x%08x after=0x%08x source_after=0x%08x\n",
                    i,sample.x,sample.y,sample.sourceBefore,sample.targetBefore,sample.targetAfter,
                    *reinterpret_cast<const volatile uint32_t *>(sva+so));
            }
            native_legacy_frame_pair_capture(
                reinterpret_cast<const volatile void *>(source->getVirtualAddress()),source->getLength(),sourceStride,
                reinterpret_cast<const volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                width,height,sourceFormat,(uintptr_t)request,(uintptr_t)surface,native_legacy_surface_id(surface));
        }
        panelPixels(3, stored == UINT64_MAX ? 0ull : (uint64_t)width * height * copyScale * copyScale);
        panelWriteRecord(3,0,displayHeight*lowScale-1);   /* H625: swap copy reached the panel */
        {uint64_t copyEnd;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyEnd));
            native_legacy_copy_timing_observed(copyEnd-copyStart,stored);
            /* H272r: the total time from kick entry to copy end, so the 99 s can be
             * attributed to a segment instead of the whole swap. */
            uint64_t nowTick;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(nowTick));
            if(detailedDiagnostics)IOLog("NATIVE_LEGACY_COPY: ticks=%llu us=%llu bytes=%llu kick_us=%llu\n",
                  (unsigned long long)(copyEnd-copyStart),
                  (unsigned long long)((copyEnd-copyStart)/24),
                  (unsigned long long)stored,
                  (unsigned long long)((nowTick-kickStart)/24));
        }
        /* H762 FGRID: snapshot BOTH sides of this very frame's copy. The dst read happens
         * after the dsb above, so it reflects THIS copy; treat it as GOP-buffer content,
         * not physical-panel confirmation. */
        if(detailedDiagnostics){const volatile unsigned char *sva=reinterpret_cast<const volatile unsigned char *>(source->getVirtualAddress());
         const volatile unsigned char *dva=reinterpret_cast<const volatile unsigned char *>(bootMapping->getVirtualAddress());
          if(copyScale==1){
             native_legacy_fgrid(sva,(uint64_t)source->getLength(),(uint64_t)sourceStride,dva,(uint64_t)bootMapping->getLength(),(uint64_t)video.v_rowBytes,width,height,sourceFormat,(uint32_t)native_legacy_swap_seq(),'s');
             native_legacy_fgrid(sva,(uint64_t)source->getLength(),(uint64_t)sourceStride,dva,(uint64_t)bootMapping->getLength(),(uint64_t)video.v_rowBytes,width,height,sourceFormat,(uint32_t)native_legacy_swap_seq(),'d');
         }}
        /* H272r: read back what is actually in the scanout right now - numeric proof of
         * who wrote last, independent of whatever the console decided to draw. */
        if(detailedDiagnostics){
            volatile uint32_t *scan=(volatile uint32_t *)bootMapping->getVirtualAddress();
            const uint64_t stride4=video.v_rowBytes/4;
            IOLog("NATIVE_LEGACY_RAW: entry=%llu desc=%llu map=%llu kick=%llu\\n",(unsigned long long)tEntry,(unsigned long long)tDescriptor,(unsigned long long)tMap,(unsigned long long)kickStart);
            IOLog("NATIVE_LEGACY_RAW2: layout=%llu scan=%llu copy=%llu\\n",(unsigned long long)tLayout,(unsigned long long)tScan,(unsigned long long)copyStart);
            IOLog("NATIVE_LEGACY_STAMPS: entry_us=%llu descriptor_us=%llu map_us=%llu\n",(unsigned long long)((tDescriptor-tEntry)/24),(unsigned long long)((tMap-tDescriptor)/24),(unsigned long long)((kickStart-tMap)/24));
            {static bool prepShown;if(!prepShown){prepShown=true;char pb[120];if(native_legacy_prepare_report(pb,sizeof pb))IOLog("NATIVE_LEGACY_PREPARE: %s\n",pb);}}
            IOLog("NATIVE_LEGACY_READBACK: tl=%08x c=%08x br=%08x q=%08x\n",
                  scan[0],
                  scan[stride4*(height/2)+width/2],
                  scan[stride4*(height-1)+width-1],
                  scan[stride4*(height/4)+width/4]);
            /* H701 (STATUS 408): four read-back points cannot describe the
             * frame (an all-zero quad proves nothing about the rest).  This
             * samples the SOURCE surface and the scanout at the SAME 64
             * grid points and reports equality, the first mismatch and the
             * per-side zero counts: clear-fill vs empty-surface vs
             * content-present-but-unpresented become separable.  64 device
             * reads only; no locks, no allocation. */
            {const volatile uint32_t *src=
                 reinterpret_cast<const volatile uint32_t *>(source->getVirtualAddress());
             const uint64_t sstride4=sourceStride/4;
             uint32_t same=0,diff=0,firstd=0xffffffffu,zs=0,zd=0,nz=0,fnz=0;
             uint32_t s0=0,d0=0,sM=0,dM=0,sB=0,dB=0;
             /* H748: capture the first three differing grid points with both
              * values.  H747L showed diff 2-29 with src all-zero (zs=256): the
              * scanout alone carries non-zero pixels there - values decide
              * progress-bar/pattern residue vs any real presentation. */
             uint32_t dyy[3]={0xffffffffu,0xffffffffu,0xffffffffu},dxx[3]={},dsv[3]={},ddv[3]={};unsigned dn=0;
             if(src && sstride4){
                 for(unsigned sy=0;sy<16;sy++)for(unsigned sx=0;sx<16;sx++){
                     uint32_t yy=(uint32_t)(((uint64_t)height*(2*sy+1))/32);
                     uint32_t xx=(width*(2*sx+1))/32;
                     uint32_t sv=src[(uint64_t)yy*sstride4+xx];
                     uint32_t dv=scan[(uint64_t)yy*stride4+xx];
                     if(!sv)zs++;
                     else {++nz;if(!fnz)fnz=yy*65536u+xx;}
                     if(!dv)zd++;
                     if(sv==dv)same++;
                     else {diff++;if(firstd==0xffffffffu)firstd=yy*65536u+xx;if(dn<3){dyy[dn]=yy;dxx[dn]=xx;dsv[dn]=sv;ddv[dn]=dv;++dn;}}
                     if(sy==0&&sx==0){s0=sv;d0=dv;}
                     if(sy==8&&sx==8){sM=sv;dM=dv;}
                     if(sy==15&&sx==15){sB=sv;dB=dv;}
                 }
                 IOLog("NATIVE_LEGACY_SAMPLE: same=%u diff=%u first=%u zs=%u zd=%u nz=%u fnz=%ux%u s0=%08x d0=%08x sM=%08x dM=%08x sB=%08x dB=%08x\n",
                     same,diff,firstd,zs,zd,nz,fnz>>16,fnz&0xffffu,s0,d0,sM,dM,sB,dB);
                 for(unsigned q=0;q<dn;q++)IOLog("NATIVE_LEGACY_SDIFF: p%u=%ux%u s=%08x d=%08x\n",q,dyy[q],dxx[q],dsv[q],ddv[q]);
                 native_legacy_surface_scan(reinterpret_cast<uintptr_t>(surface),zs,256u,fnz);
             }}
        }
                {uint32_t sid=native_legacy_surface_id(surface);
                /* H747F: verifiable transfer identity for the swap buffer. Only
                 * SUPPORTED IOMemoryDescriptor APIs on the already-mapped source
                 * (never a guessed offset): kernel map address, mapped length, and
                 * the first physical segment. Correlation limit: kva/seg identify
                 * THIS buffer for this boot inside the kernel; they are NOT the
                 * userland IOSurfaceID. */
                uint64_t kva=(uint64_t)source->getAddress();
                uint64_t mlen=(uint64_t)source->getLength();
                IOByteCount seglen=0;
                uint64_t seg1=(uint64_t)source->getPhysicalSegment(0,&seglen,0);
                native_legacy_surface_record(reinterpret_cast<uintptr_t>(surface), (uint32_t)native_legacy_surface_width(surface), (uint32_t)native_legacy_surface_height(surface), sourceFormat, native_legacy_surface_planes(surface), sid, kva, mlen, seg1, (uint32_t)seglen);
                }
        OSSafeReleaseNULL(source);transferred=true;havePresentedContent=true;
        native_legacy_transfer_observed(kIOReturnSuccess,request,length);
        finishTransfer(request);
    }
    // The GPU client reported its copy (status 0) or lost it. Success retires the swap like a finished copy; anything else uses the CPU copy.
    void finishGpuSwap(int status) {
        const OriginalLegacySwapRequest *request=gpuRequest;
        if(!request)return;
        gpuRequest=nullptr;
        if(status==0) {
            native_legacy_transfer_observed(kIOReturnSuccess,request,gpuLength);
            finishTransfer(request,true);return;
        }
        native_legacy_gpu_fallback_observed(status);
        transferred=false;gpuBypass=true;kickSwapQueue();
    }
    // Separately gated retirement after a real scanout store, shared by copied and blank frames.
    void finishTransfer(const OriginalLegacySwapRequest *request,bool force=false) {
        unsigned retire=0,cpuPresent=0;
        PE_parse_boot_argn("offline-legacy-retire",&retire,sizeof(retire));
        PE_parse_boot_argn("offline-legacy-cpu-present",&cpuPresent,sizeof(cpuPresent));
        if(retire==1 || cpuPresent==1 || force) {
            // Only after the real copy and store barrier: select the actual
            // pending head and let the unchanged family release it and wake
            // waiters. This reports memory scanout completion, not a panel
            // vblank or hardware fence. Producer completion must precede
            // submission; this does not implement asynchronous GPU sync.
            if(!activateOnlyPendingSwap(request))return;
            removeValidated(request);
            IOMobileFramebufferLegacy::completeCurrentSwap();
            native_legacy_retirement_observed(this);
            // The unchanged family has retired this generation and released
            // its current reference. Permit the next independently validated
            // single pending frame. Keep the latch set while completion can
            // reenter this method, and whenever retirement remains disabled.
            transferred=false;
            kickSwapQueue();
        }
    }
    bool cancelSwapsAfterTimeout() override {
        native_legacy_swap_timeouts=native_legacy_swap_timeouts+1;
        transferred=false;
        gpuRequest=nullptr;
        gpuLength=0;
        gpuBypass=false;
        havePresentedContent=false;
        shadowValid=false;
        for(auto &entry:validated)entry=nullptr;
        static unsigned trace;
        if(trace<8){++trace;IOLog("NATIVE_H896_SWAP_TIMEOUT: total=%llu scale=%u\n",
            (unsigned long long)native_legacy_swap_timeouts,lowScale);}
        return true;
    }
    IOReturn collectCompletionReports(uint32_t,void *,uint32_t *count,uint32_t) override {
        // The original completion helper passes null optional outputs and
        // ignores this IOReturn. GOP exposes no hardware completion telemetry.
        if(count)*count=0;
        return kIOReturnUnsupported;
    }
    bool validateSwap(const OriginalLegacySwapRequest *request) override {
        // Qualified original request fields are packed; use memcpy for each
        // access. Accept only one full-frame, untransformed, nonplanar BGRA
        // surface with real original backing memory. No generic capability
        // or success is supplied for other layer/format/geometry contracts.
        auto bytes=reinterpret_cast<const unsigned char *>(request);
        auto word=[&](unsigned offset){uint32_t value=0;memcpy(&value,bytes+offset,4);return value;};
        OSObject *surface=nullptr;unsigned reason=1;bool accepted=false;
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-validate",&enabled,sizeof(enabled));
        if(enabled==1 && logicalPM && primary && bootMapping && request) {
            reason=2;OSObject *surfaces[4]={};memcpy(surfaces,bytes+2624,sizeof(surfaces));surface=surfaces[0];
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            if(surface && surface->metaCast("IOSurface") && !surfaces[1] && !surfaces[2] && !surfaces[3] &&
               native_legacy_single_layer_state(word(792),word(796),word(800))) {
                reason=3;bool rectangles=true;
                const uint32_t physicalWidth=width*lowScale,physicalHeight=height*lowScale;
                const uint32_t requestWidth=word(816),requestHeight=word(820);
                const bool logicalGeometry=width && height && requestWidth==width && requestHeight==height;
                const bool physicalGeometry=lowScale>1 && width && height &&
                    requestWidth==physicalWidth && requestHeight==physicalHeight;
                const unsigned rectOffsets[]={17,81};
                for(unsigned offset: rectOffsets) {
                    uint32_t rect[4]={};memcpy(rect,bytes+offset,sizeof(rect));
                    const bool logicalRect=rect[0]==0 && rect[1]==0 && rect[2]==width && rect[3]==height;
                    const bool physicalRect=rect[0]==0 && rect[1]==0 && rect[2]==physicalWidth && rect[3]==physicalHeight;
                    rectangles=rectangles && (logicalRect || physicalRect);
                }
                bool options=true;for(unsigned offset=804;offset<=812;offset+=4)options=options && word(offset)==0;
                if(width && height && rectangles && options && (logicalGeometry || physicalGeometry)) {
                    reason=4;
                    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
                    const uint32_t surfaceWidth=native_legacy_surface_width(surface);
                    const uint32_t surfaceHeight=native_legacy_surface_height(surface);
                    const bool physicalSurface=lowScale==2 && surfaceWidth>=physicalWidth && surfaceHeight>=physicalHeight;
                    const uint32_t countWidth=physicalSurface?physicalWidth:width;
                    const uint32_t countHeight=physicalSurface?physicalHeight:height;
                    // A surface larger than the display (rows or lines padded to the GPU's alignment) is accepted: only the visible rectangle,
                    // which the request's rectangles already name as the whole display, is copied.
                    if(surfaceWidth>=countWidth && surfaceHeight>=countHeight &&
                       nativeBgra(native_legacy_surface_format(surface),native_legacy_surface_planes(surface)) &&
                       memory && memory->metaCast("IOMemoryDescriptor") &&
                       native_legacy_surface_bounds(countWidth,countHeight,
                           native_legacy_surface_bytestride(countWidth,native_legacy_surface_format(surface),
                               native_legacy_surface_stride(surface)),
                           native_legacy_surface_allocation(surface),memory->getLength())) {
                        reason=0;accepted=true;
                    } else {
                        native_legacy_surface_rejected(surfaceWidth,surfaceHeight,
                            native_legacy_surface_format(surface),native_legacy_surface_planes(surface),native_legacy_surface_stride(surface),
                            native_legacy_surface_allocation(surface),memory?memory->getLength():0);
                    }
                } else {
                    static unsigned geometryTrace;
                    const unsigned trace=__atomic_add_fetch(&geometryTrace,1,__ATOMIC_RELAXED);
                    if(trace<8) {
                        uint32_t r0[4]={},r1[4]={},state[3]={},flags[3]={};
                        memcpy(r0,bytes+17,sizeof(r0));memcpy(r1,bytes+81,sizeof(r1));
                        for(unsigned i=0;i<3;++i){memcpy(&state[i],bytes+792+i*4,4);memcpy(&flags[i],bytes+804+i*4,4);}
                        IOLog("NATIVE_H897_SWAP_GEOM: logical=%ux%u physical=%ux%u request=%ux%u rect0=%u,%u,%u,%u rect1=%u,%u,%u,%u options=%u/%u/%u state=%u/%u/%u logical_ok=%u physical_ok=%u\n",
                            width,height,physicalWidth,physicalHeight,requestWidth,requestHeight,
                            r0[0],r0[1],r0[2],r0[3],r1[0],r1[1],r1[2],r1[3],flags[0],flags[1],flags[2],
                            state[0],state[1],state[2],logicalGeometry?1u:0u,physicalGeometry?1u:0u);
                    }
                }
            }
        }
        if(!accepted && reason==2 && !surface && enabled==1) {
            // No surface in any slot and every updated layer disabled over black: present a blank screen.
            OSObject *none[4]={};memcpy(none,bytes+2624,sizeof(none));
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            bool options=true;for(unsigned offset=804;offset<=812;offset+=4)options=options && word(offset)==0;
            const bool logicalSize=word(816)==width && word(820)==height;
            const bool physicalSize=lowScale>1 && word(816)==width*lowScale && word(820)==height*lowScale;
            if(!none[0] && !none[1] && !none[2] && !none[3] && width && height && options &&
               (logicalSize || physicalSize) && native_legacy_blank_state(word(792),word(796),word(800))) {
                reason=5;accepted=true;
            }
        }
        if(accepted)addValidated(request);else removeValidated(request);
        native_legacy_swap_validation_observed(accepted,reason,request,surface);return accepted;
    }
    // The original slot-188 caller passes a uint32_t output and consumes an
    // IOReturn. Its implementation assumes an AppleARMIODevice provider.
    // Query our actual generic provider instead; GOP supplies no dot pitch.
    IOReturn getDotPitch(uint32_t *pitch) override {
        if(!pitch)return kIOReturnBadArgument;
        *pitch=0;IOService *provider=getProvider();if(!provider)return kIOReturnNotReady;
        OSObject *property=provider->getProperty("dot-pitch");
        if(!property)return kIOReturnNotFound;
        OSData *data=OSDynamicCast(OSData,property);
        if(!data || data->getLength()!=sizeof(*pitch))return kIOReturnBadArgument;
        memcpy(pitch,data->getBytesNoCopy(),sizeof(*pitch));return kIOReturnSuccess;
    }
    // Selector 74 enumerates optional frame-info trace keys, not display
    // modes. This backend implements no trace-key subscription contract.
    IOReturn supportedFrameInfo(uint32_t,uint32_t *count,char *key,uint32_t *mask) override {
        if(!count || !key || !mask)return kIOReturnBadArgument;
        *count=0;*mask=0;bzero(key,64);return kIOReturnUnsupported;
    }
    IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **client) override {
        native_legacy_client_enter(task,type);
        // DinnerABC parity: the FDR loader is allowed to create the real user
        // client. It is the original family's client, not a synthetic shadow.
        IOReturn status=IOMobileFramebufferLegacy::newUserClient(task,security,type,client);
        native_legacy_client_observed(status,status==kIOReturnSuccess && client?*client:nullptr);return status;
    }
    bool startHardware() override {
        unsigned enabled=0;
        PE_parse_boot_argn("offline-legacy-gop",&enabled,sizeof(enabled));
        IOLog("NATIVE_LEGACY: startHardware gop=%u\n",enabled);
        if(enabled!=1)return false;
        PE_Video video={};IOService *provider=getProvider();
        IOLog("NATIVE_LEGACY: startHardware provider=%p\n",provider);
        if(!provider || PE_current_console(&video) || !video.v_baseAddr ||
           !video.v_width || !video.v_height || video.v_depth!=32 || video.v_rotate ||
           video.v_width>16384 || video.v_height>16384 || video.v_rowBytes<video.v_width*4 ||
           video.v_rowBytes>UINT64_MAX/video.v_height)return false;
        IOLog("NATIVE_LEGACY: startHardware video=%llx %lux%lu row=%lu display=%lu\n",(unsigned long long)video.v_baseAddr,(unsigned long)video.v_width,(unsigned long)video.v_height,(unsigned long)video.v_rowBytes,(unsigned long)video.v_display);
        IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapDefaultCache);
        IOLog("NATIVE_LEGACY: startHardware mapping=%p\n",mapping);
        if(!mapping)return false;
        bool valid=mapping->getVirtualAddress() && mapping->getPhysicalAddress()==video.v_baseAddr &&
                   mapping->getLength()==video.v_rowBytes*video.v_height;
        if(valid) {
            unsigned low=0;PE_parse_boot_argn("-lr",&low,sizeof low);
            if(low==1 && !(video.v_width&1) && !(video.v_height&1) && !lowRow) {
                lowRow=static_cast<uint64_t *>(IOMalloc(sizeof(uint64_t)*(video.v_width/2)));
                if(lowRow){lowRowPixels=(uint32_t)video.v_width/2;lowScale=2;}
            }
            native_legacy_lowres_scale=lowScale;
            installBootDimensions((uint32_t)video.v_width/lowScale,(uint32_t)video.v_height/lowScale);
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            // H163: what the framework can actually read from this provider.
            // The display list / mode build reads canvas-width/canvas-height
            // from the IODeviceTree parent, and MobileGestaltHelper asks for
            // the dot pitch (selector 28); print whether either exists.
            auto providerWord=[&](const char *key,uint32_t &value)->bool {
                OSObject *property=provider->getProperty(key);
                OSData *data=OSDynamicCast(OSData,property);
                if(!data || data->getLength()!=sizeof(value))return false;
                memcpy(&value,data->getBytesNoCopy(),sizeof(value));return true;
            };
            uint32_t canvasW=0,canvasH=0,pitch=0;
            bool hasCanvasW=providerWord("canvas-width",canvasW);
            bool hasCanvasH=providerWord("canvas-height",canvasH);
            bool hasPitch=providerWord("dot-pitch",pitch);
            IOLog("NATIVE_LEGACY: dims %ux%u canvas=%u:%u,%u:%u dotpitch=%u:%u\n",
                  width,height,hasCanvasW?1:0,canvasW,hasCanvasH?1:0,canvasH,
                  hasPitch?1:0,pitch);
            valid=width*lowScale==video.v_width && height*lowScale==video.v_height;
            if(valid) {
                OSSafeReleaseNULL(bootMapping);bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;
                valid=native_legacy_gop_mapping_observed(this,bootMapping,(uint32_t)video.v_width,(uint32_t)video.v_height);
                /* H616: what the scanout target actually is, before anything tries to
                 * map it for the GPU. The log line below read the mapping variable
                 * after it had been moved into bootMapping, so it printed zero on
                 * every successful start. The segment walk answers whether the
                 * framebuffer is one contiguous range or scattered pages, which
                 * decides whether a single page-table range could describe it. */
                if(valid && bootMapping) {
                    native_legacy_scanout[0]=(uint64_t)bootMapping->getPhysicalAddress();
                    native_legacy_scanout[1]=(uint64_t)bootMapping->getLength();
                    native_legacy_scanout[2]=(uint64_t)video.v_width;
                    native_legacy_scanout[3]=(uint64_t)video.v_height;
                    native_legacy_scanout[4]=(uint64_t)video.v_rowBytes;
                    native_legacy_scanout[5]=(uint64_t)video.v_baseAddr;
                    native_legacy_scanout[7]=primary?1u:0u;
                    uint32_t segments=0;
                    IOByteCount firstLength=0;
                    for(IOByteCount at=0; at<bootMapping->getLength() && segments<4096u; ++segments) {
                        IOByteCount pieceLength=0;
                        const IOByteCount segment=bootMapping->getPhysicalSegment(at,&pieceLength,0);
                        if(!segment || !pieceLength) break;
                        if(!segments) firstLength=pieceLength;
                        at+=pieceLength;
                    }
                    native_legacy_scanout[6]=(uint64_t)segments;
                    native_legacy_scanout[8]=(uint64_t)firstLength;
                    IOLog("NATIVE_LEGACY: scanout phys=%llx len=%llu %ux%u rowbytes=%u base=%llx segments=%u first=%llu primary=%u\n",
                          (unsigned long long)native_legacy_scanout[0],(unsigned long long)native_legacy_scanout[1],
                          (unsigned)video.v_width,(unsigned)video.v_height,(unsigned)video.v_rowBytes,
                          (unsigned long long)video.v_baseAddr,(unsigned)segments,
                          (unsigned long long)firstLength,(unsigned)native_legacy_scanout[7]);
                    IOLog("NATIVE_H896_LOWRES: scale=%u logical=%ux%u physical=%ux%u row=%u\n",
                          lowScale,width,height,(unsigned)video.v_width,(unsigned)video.v_height,
                          (unsigned)video.v_rowBytes);
                }
            }
        }
        IOLog("NATIVE_LEGACY: startHardware valid=%d phys=%llx len=%llu\n",valid, bootMapping?(unsigned long long)bootMapping->getPhysicalAddress():0, bootMapping?(unsigned long long)bootMapping->getLength():0);
        OSSafeReleaseNULL(mapping);return valid;
    }
#define LEAF(n) __attribute__((noreturn,noinline)) void opaque##n() override { native_legacy_backend_guard(n,this,__builtin_return_address(0)); }
    LEAF(211)
    LEAF(245)
    LEAF(246)
    LEAF(306)
    LEAF(307)
    LEAF(338)
#undef LEAF
};
OSDefineMetaClassAndStructors(NativeLegacyDisplay,IOMobileFramebufferLegacy)
extern "C" int native_legacy_test_pattern(void) {
    native_h868_pattern_diag[0]=native_h868_pattern_diag[0]+1;
    if(!gTestDisplay){native_h868_pattern_diag[1]=native_h868_pattern_diag[1]+1;native_h868_pattern_diag[8]=1;return 0;}
    return gTestDisplay->drawTestPattern();
}
// H315: panic paint entry.  Absent (weak_import) in builds without the display archive, which is
// why the caller checks the pointer before using it.
extern "C" void native_legacy_panic_paint(uint32_t color) {if(gPanicDisplay)gPanicDisplay->panicPaint(color);}
extern "C" void native_legacy_progress(unsigned step,unsigned total) {if(gPanicDisplay)gPanicDisplay->progress(step,total);}
extern "C" void native_legacy_heartbeat_cell(void) {sheng_cpufreq_tick();if(gTestDisplay)gTestDisplay->drawHeartbeatCell();}
extern "C" void native_legacy_slot_cell(void) {if(gTestDisplay)gTestDisplay->drawSlotCell();}
extern "C" void native_legacy_usb_cell(void) {if(gTestDisplay)gTestDisplay->drawUsbCell();}
IOService *native_legacy_display_allocate(void) {return new NativeLegacyDisplay;}
extern "C" void native_legacy_gpu_complete(void *display,int status) {if(display)static_cast<NativeLegacyDisplay *>(display)->gpuComplete(status);}

/* H776/H830: file-scope CPU tally helper (STATUS 614/680) - keeps the
 * kernel's cpu_number() prototype confined to this translation unit. The
 * mask records distinct callbacks; the per-core sample counters show
 * cumulative scheduled execution after every 10 s heartbeat. */
extern "C" volatile uint32_t native_cpu_samples[8] = {};
extern "C" void native_cpu_observe_here(void){
    const unsigned cpu = cpu_number() & 31u;
    if(cpu >= 8u) return;
    __atomic_fetch_or(&native_cpu_seen_mask,1u<<cpu,__ATOMIC_RELAXED);
    __atomic_fetch_add(&native_cpu_samples[cpu],1u,__ATOMIC_RELAXED);
}
