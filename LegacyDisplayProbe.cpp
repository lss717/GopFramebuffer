// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded offline original lifecycle instrument; no desktop claim.
#include "NativeLegacyRequest.h"
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <kern/task.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
extern "C" kmod_info_t g_kernel_kmod_info;
/* H701: submitting-thread identity for the swap-path records (STATUS 408).
 * thread_tid is already declared by the in-tree kernel headers (uint64_t). */
extern "C" struct thread *current_thread(void);
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" volatile uint32_t native_boot_flags;
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
extern "C" IOService *native_gop_presenter_create(void);
// H168: the accelerator class derives from the original IOAcceleratorES, so its
// parent metaclass must exist before this kmod registers its classes.
extern "C" void native_a540_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeA540AcceleratorProbe.cpp");
extern "C" int native_a540_accelerator_probe(void);
// H116: the UFS probe exports this to force one log flush from the display event
// path, which still runs after the UFS read path has gone quiet.
extern "C" void native_log_flush_hook(void) __attribute__((weak_import));
extern "C" void native_journal_add(unsigned, uint32_t, uint32_t, uint32_t, uint32_t, uint64_t, const char *);
static IOService *pendingLegacyDisplay;
static IOService *activeGOPPresenter,*activeGOPNub;
// GPU hand-off presenter (sheng-fb-gpu=1, phase 4): lives beside the display driver, which offers it frames instead of copying them.
static IOService *gpuHandoffPresenter;
extern "C" bool native_gop_gpu_offer(IOService *,void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height);
extern "C" void native_gop_presenter_set_source(IOService *presenter,IOService *nub);
volatile uint32_t native_legacy_gpu_fallbacks,native_legacy_gpu_last_status;
// H158: the hand-started instance is retained again; the personality path is
// disabled because it made IOKit match every IOPlatformDevice personality.
static IOService *activeLegacyDisplay;
// Keep one diagnostic mapping alive until reboot, even after backend stop.
// The pulse is permanently closed before any system-frame copy.
static IOMemoryMap *diagnosticAnchorMapping;
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) __attribute__((weak_import));
static IORegistryEntry *unitScaleChosen;
static bool unitScaleAdded,unitRotationAdded;
static void finishUnitScalePolicy(bool keep) {
    if(unitScaleChosen && !keep) {
        if(unitScaleAdded)unitScaleChosen->removeProperty("display-scale");
        if(unitRotationAdded)unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen);unitScaleAdded=false;unitRotationAdded=false;
}
static void publishRegistryWord64(IORegistryEntry *entry,const char *key,uint64_t value) {
    if(!entry)return;
    OSData *data=OSData::withBytes(&value,sizeof(value));
    if(data){entry->setProperty(key,data);OSSafeReleaseNULL(data);}
}
static void publishRegistryWord32(IORegistryEntry *entry,const char *key,uint32_t value) {
    if(!entry)return;
    OSData *data=OSData::withBytes(&value,sizeof(value));
    if(data){entry->setProperty(key,data);OSSafeReleaseNULL(data);}
}
static bool publishOrMatchWord(IORegistryEntry *entry,const char *key,uint32_t value,bool &added) {
    OSObject *previous=entry->getProperty(key);
    if(previous) {
        OSData *data=OSDynamicCast(OSData,previous);uint32_t word=0;
        if(!data || data->getLength()!=sizeof(word))return false;
        memcpy(&word,data->getBytesNoCopy(),sizeof(word));return word==value;
    }
    OSData *data=OSData::withBytes(&value,sizeof(value));
    bool result=data && entry->setProperty(key,data);OSSafeReleaseNULL(data);added=result;return result;
}
extern "C" {
volatile uint32_t native_legacy_stage;
volatile int native_legacy_meta_status=-1;
volatile uint32_t native_legacy_init_result,native_legacy_start_result,native_legacy_probe_match;
volatile uint32_t native_legacy_parent_match,native_legacy_object_size,native_legacy_released;
volatile uint64_t native_legacy_object,native_legacy_nub,native_legacy_workloop;
volatile uint32_t native_legacy_guard_slot;
volatile uint64_t native_legacy_guard_object,native_legacy_guard_caller;
volatile int native_legacy_surface_status=-1;
volatile uint32_t native_legacy_surface_found;
volatile uint64_t native_legacy_video_base,native_legacy_video_bytes;
volatile uint64_t native_legacy_gop_map,native_legacy_gop_virtual,native_legacy_gop_physical,native_legacy_gop_bytes;
volatile uint32_t native_legacy_gop_width,native_legacy_gop_height;
volatile uint32_t native_legacy_registration_calls,native_legacy_properties_length;
volatile uint32_t native_legacy_dt_attached;
volatile int native_legacy_unit_scale_status=-1;
volatile uint32_t native_legacy_unit_scale_calls,native_legacy_chosen_scale,native_legacy_chosen_rotation;
volatile uint32_t native_legacy_pm_stage,native_legacy_pm_calls,native_legacy_pm_callbacks,native_legacy_pm_ordinal;
volatile int native_legacy_pm_status=-1;
/* H868: one bounded record for the one-shot provider start transaction and one
 * for the shared corner-status draw path. Indices are documented at their use
 * sites; no allocation or worker is added. */
volatile uint32_t native_h868_start_diag[16];
volatile uint32_t native_h868_pattern_diag[16];
/* H869: bounded lifecycle record from class construction through the
 * display->start(nub) call/return. Indices are documented at each update. */
volatile uint32_t native_h869_probe_diag[32];
volatile uint32_t native_legacy_swap_validation_calls,native_legacy_swap_validation_result,native_legacy_swap_validation_reason;
volatile uint64_t native_legacy_swap_request,native_legacy_swap_surface;
volatile uint32_t native_legacy_transfer_calls;
volatile int native_legacy_transfer_status=-1;
volatile uint64_t native_legacy_transfer_bytes,native_legacy_transfer_request;
volatile uint32_t native_legacy_retirement_calls,native_legacy_retired_generation,native_legacy_presented_generation,native_legacy_retired_frames;
volatile uint64_t native_legacy_retired_current,native_legacy_retired_pending;
char native_legacy_properties[4096];
volatile uint32_t native_legacy_client_calls,native_legacy_client_type;
volatile int native_legacy_client_pid,native_legacy_client_status=-1;
volatile uint64_t native_legacy_client_task,native_legacy_client_object;
char native_legacy_client_class[64];
char native_legacy_client_comm[64];
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern int boot_progress_prepare_scanout(void) __attribute__((weak_import));
extern void boot_progress_cancel_scanout(void) __attribute__((weak_import));
extern void boot_progress_stage(const char *) __attribute__((weak_import));
volatile uint32_t native_legacy_prepare_calls,native_legacy_prepare_reason,native_legacy_prepare_attempts;
volatile uint32_t native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts;
volatile uint64_t native_legacy_prepare_wait_us;
static uint64_t probeNowUs(void) {uint64_t ns;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
static unsigned native_legacy_phase_from_boot_args(void) {
    unsigned phase=1;
    if(!PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase))){
        native_h869_probe_diag[28]=2;
        (void)PE_parse_boot_argn("lp",&phase,sizeof(phase));
    } else {
        native_h869_probe_diag[28]=1;
    }
    return phase;
}
bool native_legacy_prepare_scanout(void) {
    native_legacy_prepare_calls=native_legacy_prepare_calls+1;native_legacy_prepare_reason=0;native_legacy_prepare_attempts=0;
    if (!boot_progress_prepare_scanout) return true;
    if (ml_at_interrupt_context()) {native_legacy_prepare_reason=1;return false;}
    if (!ml_get_interrupts_enabled()) {native_legacy_prepare_reason=2;return false;}
    // Yield to any in-flight diagnostic writer; never spin on a preempted
    // holder or claim a frame that the console can still overwrite.
    const uint64_t began=probeNowUs();
    for (unsigned attempt=0;attempt<100;++attempt) {
        native_legacy_prepare_attempts=attempt+1;
        if (boot_progress_prepare_scanout()) {
            if(attempt) {
                native_legacy_prepare_retried=native_legacy_prepare_retried+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
                if(attempt+1>native_legacy_prepare_max_attempts)native_legacy_prepare_max_attempts=attempt+1;
            }
            return true;
        }
        IOSleep(1);
    }
    native_legacy_prepare_failures=native_legacy_prepare_failures+1;native_legacy_prepare_wait_us=native_legacy_prepare_wait_us+(probeNowUs()-began);
    native_legacy_prepare_reason=3;
    if(boot_progress_cancel_scanout)boot_progress_cancel_scanout();
    return false;
}
__attribute__((noinline)) void native_legacy_display_checkpoint(void) {__asm__ volatile("" ::: "memory");}
__attribute__((noinline)) void native_legacy_gop_mapping_checkpoint(void) {__asm__ volatile("" ::: "memory");}
__attribute__((noinline)) void native_legacy_client_checkpoint(void) {__asm__ volatile("" ::: "memory");}
void native_legacy_pm_observed(unsigned stage,IOReturn status,unsigned long ordinal) {
    native_legacy_pm_stage=stage;native_legacy_pm_status=status;native_legacy_pm_ordinal=(uint32_t)ordinal;
    native_legacy_pm_calls=native_legacy_pm_calls+1;
    if(stage==3)native_legacy_pm_callbacks=native_legacy_pm_callbacks+1;
}
/* H708: producer attribution for accepted swaps (STATUS 416). The checkpoint
 * runs on the client thread that called the swap selector, so current_thread
 * and current_proc there ARE the submitter, alive and legal to read. Keep a
 * bounded per-thread histogram: the first four accepted swaps still print the
 * full request dump, and every distinct submitter thread gets one description
 * line in the 300 s heartbeat dump no matter how many frames it sends. */
struct AcceptThreadStat {
    uintptr_t thread;uint64_t tid;int pid;uint32_t resolved;char comm[20];
    uint64_t count,first_us,last_us;
};
static AcceptThreadStat acceptThreads[4];
static uint64_t acceptThreadOverflow;
/* H711 (STATUS 420): per-surface registry for the pixel-provenance question.
 * Keys are POINTER VALUES only, captured on legal threads: the accept
 * checkpoint runs on the submitting client thread (pid/comm via current_proc
 * there); dims and scan outcomes are filled from kickOnce where metaCast has
 * proven the object live. Nothing is dereferenced at validate time (H705).
 * One line per new entry, per dims fill and per first content sighting;
 * 16-entry bound, overflow counted. */
struct SurfaceReg {
    uintptr_t ptr;uint64_t first_us,last_us;uint32_t submits;
    int spid;uint64_t stid;char comm[20];uint32_t who;
    uint32_t w,h,fmt,planes,dims;
    uint32_t scans,nz_scans;
    uint32_t v9c;
};
static SurfaceReg surfaceRegs[16];static uint64_t surfaceRegOverflow;
static SurfaceReg *surfaceRegSlot(uintptr_t ptr,bool create) {
    for(unsigned i=0;i<16;++i)if(surfaceRegs[i].ptr==ptr&&ptr)return &surfaceRegs[i];
    if(!create)return nullptr;
    for(unsigned i=0;i<16;++i)if(!surfaceRegs[i].ptr) {
        SurfaceReg &r=surfaceRegs[i];
        r.ptr=ptr;r.first_us=probeNowUs();r.last_us=r.first_us;r.submits=1;
        r.spid=0;r.stid=0;r.who=0;r.dims=0;r.scans=0;r.nz_scans=0;r.comm[0]=0;
        return &r;
    }
    ++surfaceRegOverflow;return nullptr;
}
static void acceptSurfaceObserved(uintptr_t ptr) {
    if(!ptr)return;   // validated blank swap: no surface by design
    SurfaceReg *ex=surfaceRegSlot(ptr,false);
    if(ex){++ex->submits;ex->last_us=probeNowUs();return;}
    SurfaceReg *r=surfaceRegSlot(ptr,true);
    if(!r)return;
    if(!r->who) {
        proc_t self=current_proc();
        int pid=self?proc_pid(self):0;
        r->who=1;r->spid=pid;
        struct thread *kt=current_thread();
        r->stid=kt?(uint64_t)thread_tid(kt):0ULL;
        if(pid>0)proc_name(pid,r->comm,sizeof(r->comm));
        r->comm[sizeof(r->comm)-1]=0;
        IOLog("NATIVE_SURF: new ptr=%p pid=%d comm=%s tid=%llu first_us=%llu\n",
            (void*)ptr,pid,r->comm,(unsigned long long)r->stid,(unsigned long long)r->first_us);
    }
}
extern "C" void native_legacy_surface_record(uintptr_t ptr,uint32_t w,uint32_t h,uint32_t fmt,uint32_t planes,uint32_t v9c,uint64_t kva,uint64_t mlen,uint64_t seg1,uint32_t seglen) {
    SurfaceReg *r=surfaceRegSlot(ptr,true);
    if(!r||r->dims)return;
    r->dims=1;r->w=w;r->h=h;r->fmt=fmt;r->planes=planes;r->v9c=v9c;
    /* H747E cross-check: candidate surface-ID fields on the IOSurface kernel
     * object. Known layout: +0x80 fmt, +0x98 planes, +0x9c id9c. These three
     * extra u32 are UNVERIFIED candidates (cA0/cA4/cA8) to be matched against
     * the userland IOSurfaceGetID ground truth (h747#sid). Two distinct
     * surfaces per boot make a coincidence match detectable. Read-only via
     * the same object we already deref for fmt/planes. */
    uint32_t cA0=0,cA4=0,cA8=0;
    memcpy(&cA0,(const unsigned char*)ptr+0xa0,4);
    memcpy(&cA4,(const unsigned char*)ptr+0xa4,4);
    memcpy(&cA8,(const unsigned char*)ptr+0xa8,4);
    IOLog("NATIVE_SURF: dims ptr=%p %ux%u fmt=%u planes=%u submits=%u id9c=0x%x cand=0x%x/0x%x/0x%x kva=%llx len=%llx seg=%llx/%u\n",
        (void*)ptr,w,h,fmt,planes,r->submits,r->v9c,cA0,cA4,cA8,kva,mlen,seg1,seglen);
}
extern "C" void native_legacy_surface_scan(uintptr_t ptr,uint32_t zs,uint32_t total,uint32_t first_nz_yx) {
    SurfaceReg *r=surfaceRegSlot(ptr,true);
    if(!r)return;
    ++r->scans;
    if(zs<total) {
        ++r->nz_scans;
        if(r->nz_scans==1)IOLog("NATIVE_SURF: content ptr=%p nz=%u/%u first_yx=%ux%u scans=%u id9c=0x%x\n",
            (void*)ptr,total-zs,total,first_nz_yx>>16,first_nz_yx&0xffffu,r->scans,r->v9c);
    }
}
static void acceptThreadObserved(struct thread *kt) {
    if(!kt)return;
    const uintptr_t tp=reinterpret_cast<uintptr_t>(kt);
    const uint64_t now=probeNowUs();
    for(unsigned i=0;i<4;++i) {
        if(acceptThreads[i].thread==tp) {++acceptThreads[i].count;acceptThreads[i].last_us=now;return;}
    }
    for(unsigned i=0;i<4;++i) {
        if(acceptThreads[i].thread)continue;
        AcceptThreadStat &a=acceptThreads[i];
        a.thread=tp;a.tid=(uint64_t)thread_tid(kt);a.count=1;a.first_us=now;a.last_us=now;a.resolved=0;a.comm[0]=0;
        proc_t self=current_proc();
        int pid=self?proc_pid(self):0;
        a.pid=pid;
        if(pid>0) {proc_name(pid,a.comm,sizeof(a.comm));a.comm[sizeof(a.comm)-1]=0;a.resolved=1;}
        if(!a.resolved)a.comm[0]=45; /* hyphen */
        IOLog("NATIVE_LEGACY: AT tid=%llu pid=%d r=%u comm=%s first_us=%llu\n",(unsigned long long)a.tid,a.pid,a.resolved,a.comm,(unsigned long long)a.first_us);
        return;
    }
    ++acceptThreadOverflow;
}
__attribute__((noinline)) void native_legacy_swap_validation_checkpoint(bool accepted,unsigned reason,const void *request,const void *surface) {
    __asm__ volatile("" ::: "memory");
    /* H701 (STATUS 408): an accepted swap was never described anywhere.
     * Dump the first four accepted requests with the same offsets the
     * reject capture uses (surfaces at 2624, state/options at 792/804,
     * size at 816, rects at 17/81), plus the submitting thread and the
     * IOSurfaceID property.  Runs on the client thread that called the
     * selector, so tid here IS the submitter.  Reads only. */
    static unsigned accDumped;
    if(!accepted||!request)return;
    acceptThreadObserved(current_thread());
    acceptSurfaceObserved(reinterpret_cast<uintptr_t>(surface));
    /* H747J same-transaction aggregation, runs for EVERY accepted row (the
     * per-request identity below is the reliable counter; the detailed dump
     * stays capped at 4). Repeats of one request pointer are counted, and a
     * summary row is emitted every 64 repeats so an 81-row storm is explained
     * by data, not by the cap window. Pointer equality is window-scoped:
     * address reuse/concurrency limit it to a strong-same-context hint. */
    static const void *lastReq=nullptr;
    static unsigned sameReq, distinctReq;
    if(request!=lastReq){
        if(sameReq) IOLog("NATIVE_LEGACY: accept agg prev=%p n=%u distinct=%u\n",
            lastReq,sameReq,distinctReq+1);
        lastReq=request; sameReq=1; ++distinctReq;
    } else if(++sameReq % 64u == 0u) {
        IOLog("NATIVE_LEGACY: accept agg req=%p n=%u distinct=%u\n",
            request,sameReq,distinctReq);
    }
    if(accDumped>=4)return;
    accDumped++;
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(request);
    uint64_t surfaces[4]={};memcpy(surfaces,bytes+2624,sizeof(surfaces));
    uint32_t st[3],op[3];
    for(unsigned i=0;i<3;i++){memcpy(&st[i],bytes+792+i*4,4);memcpy(&op[i],bytes+804+i*4,4);}
    uint32_t w=0,h=0;memcpy(&w,bytes+816,4);memcpy(&h,bytes+820,4);
    uint32_t r0[4]={},r1[4]={};memcpy(r0,bytes+17,16);memcpy(r1,bytes+81,16);
    /* H705 (STATUS 413): the surface pointer at validate time is NOT a
     * safe OSObject to dereference - getMetaClass/metaCast on it produced
     * an instruction-fetch panic at boot+28 through a wild vtable slot in
     * H702/703/704 (all three ended at swap validate accepted+58us with
     * lr inside this function). Print the pointer only; identity
     * (class/IOSurfaceID) moves to a place where the object is known
     * live - kickOnce already metaCasts the same surface safely. */
    struct thread *kt=current_thread();
    int apid=0;char acomm[20]="-";uint32_t ares=0;
    for(unsigned i=0;i<4;++i)if(acceptThreads[i].thread==reinterpret_cast<uintptr_t>(kt)) {apid=acceptThreads[i].pid;ares=acceptThreads[i].resolved;if(ares)memcpy(acomm,acceptThreads[i].comm,20);break;}
    IOLog("NATIVE_LEGACY: accept dump n=%u tid=%llu pid=%d comm=%s r=%u kt=%p surface=%p surfs=%llx,%llx,%llx,%llx st=%u,%u,%u op=%u,%u,%u size=%ux%u r0=%u,%u,%u,%u r1=%u,%u,%u,%u\n",
        accDumped,kt?(unsigned long long)thread_tid(kt):0ULL,apid,acomm,ares,(void*)kt,(void*)surface,
        (unsigned long long)surfaces[0],(unsigned long long)surfaces[1],
        (unsigned long long)surfaces[2],(unsigned long long)surfaces[3],
        st[0],st[1],st[2],op[0],op[1],op[2],w,h,
        r0[0],r0[1],r0[2],r0[3],r1[0],r1[1],r1[2],r1[3]);
    IOLog("NATIVE_LEGACY: accept bind n=%u req=%p rep=%u surface=%p s0=%llx (rep: window-scoped hint; agg rows are the reliable counter)\n",
        accDumped,request,sameReq,(void*)surface,(unsigned long long)surfaces[0]);
}
// Last rejected swap request, copied from the original request layout the validator reads (offsets
// qualified in NativeLegacyDisplay::validateSwap). Observation only; nothing here changes the verdict.
volatile uint32_t native_legacy_swap_accepted_count,native_legacy_swap_rejected_count,native_legacy_rej_reason;
volatile uint64_t native_legacy_rej_surfaces[4];
volatile uint32_t native_legacy_rej_state[3],native_legacy_rej_options[3],native_legacy_rej_size[2],native_legacy_rej_rects[2][4];
char native_legacy_rej_class[32];
volatile uint64_t native_legacy_rej_surface[7];   // width, height, format, planes, stride, allocation, descriptor bytes of the last rejected surface
void native_legacy_surface_rejected(uint64_t width,uint64_t height,uint32_t format,uint32_t planes,uint64_t stride,uint64_t allocation,uint64_t bytes) {
    native_legacy_rej_surface[0]=width;native_legacy_rej_surface[1]=height;native_legacy_rej_surface[2]=format;native_legacy_rej_surface[3]=planes;
    native_legacy_rej_surface[4]=stride;native_legacy_rej_surface[5]=allocation;native_legacy_rej_surface[6]=bytes;
    // H274: the verdict alone (reason=4) cannot say which of the four surface checks failed.
    IOLog("NATIVE_LEGACY_SURFACE: rejected w=%llu h=%llu fmt=%u planes=%u stride=%llu alloc=%llu bytes=%llu\n",
        (unsigned long long)width,(unsigned long long)height,(unsigned)format,(unsigned)planes,
        (unsigned long long)stride,(unsigned long long)allocation,(unsigned long long)bytes);
}
static void recordRejectedSwap(unsigned reason,const void *request,const void *surface) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(request);
    if(!bytes)return;
    native_legacy_rej_reason=reason;
    uint64_t surfaces[4]={};memcpy(surfaces,bytes+2624,sizeof(surfaces));
    for(unsigned i=0;i<4;++i)native_legacy_rej_surfaces[i]=surfaces[i];
    const unsigned stateOffsets[3]={792,796,800},optionOffsets[3]={804,808,812};
    for(unsigned i=0;i<3;++i){uint32_t a=0,b=0;memcpy(&a,bytes+stateOffsets[i],4);memcpy(&b,bytes+optionOffsets[i],4);
        native_legacy_rej_state[i]=a;native_legacy_rej_options[i]=b;}
    uint32_t w=0,h=0;memcpy(&w,bytes+816,4);memcpy(&h,bytes+820,4);native_legacy_rej_size[0]=w;native_legacy_rej_size[1]=h;
    const unsigned rectOffsets[2]={17,81};
    for(unsigned r=0;r<2;++r){uint32_t rect[4]={};memcpy(rect,bytes+rectOffsets[r],sizeof(rect));
        for(unsigned i=0;i<4;++i)native_legacy_rej_rects[r][i]=rect[i];}
    char name[32]={};
    if(surface){const OSObject *object=reinterpret_cast<const OSObject *>(surface);
        const OSMetaClass *meta=object->getMetaClass();const char *cls=meta?meta->getClassName():nullptr;
        if(cls)strlcpy(name,cls,sizeof(name));}
    memcpy(native_legacy_rej_class,name,sizeof(name));
}
// Content statistics of presented frames (copy = kind 0, blank fill = kind 1): the first 32 are kept, with the time
// in seconds since the first frame. A per-frame record shows the animation cadence and when the OS blanks the panel.
#define NATIVE_LEGACY_FRAMES 32
volatile uint32_t native_legacy_frame_count;
volatile uint32_t native_legacy_frame_kind[NATIVE_LEGACY_FRAMES];
volatile uint32_t native_legacy_frame_time[NATIVE_LEGACY_FRAMES];
volatile uint64_t native_legacy_frame_stats[NATIVE_LEGACY_FRAMES][5];
static uint64_t frameEpoch;
void native_legacy_frame_observed(unsigned kind,uint64_t count,uint64_t minx,uint64_t miny,uint64_t maxx,uint64_t maxy) {
    uint32_t n=native_legacy_frame_count;
    uint64_t now,frequency;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(now));__asm__ volatile("mrs %0, cntfrq_el0":"=r"(frequency));
    if(!frameEpoch)frameEpoch=now;
    if(n<NATIVE_LEGACY_FRAMES) {
        native_legacy_frame_kind[n]=kind;
        native_legacy_frame_time[n]=frequency?(uint32_t)((now-frameEpoch)/frequency):0;
        native_legacy_frame_stats[n][0]=count;native_legacy_frame_stats[n][1]=minx;native_legacy_frame_stats[n][2]=miny;
        native_legacy_frame_stats[n][3]=maxx;native_legacy_frame_stats[n][4]=maxy;
    }
    native_legacy_frame_count=n+1;
}
volatile uint32_t native_legacy_frame_color_values[8][4];
volatile uint64_t native_legacy_frame_color_counts[8][4],native_legacy_frame_color_other[8];
// Called right after the matching native_legacy_frame_observed(); fills slot count-1 (or the blank slot).
void native_legacy_frame_colors_observed(const uint32_t *colors,const uint64_t *counts,uint64_t other) {
    uint32_t n=native_legacy_frame_count;
    if(!n || n>8)return;   // dominant colours are kept for the first eight frames only
    n-=1;
    for(unsigned i=0;i<4;++i){native_legacy_frame_color_values[n][i]=colors[i];native_legacy_frame_color_counts[n][i]=counts[i];}
    native_legacy_frame_color_other[n]=other;
}

// H872: capture the first accepted frame's source and post-copy GOP scanout as
// paired sparse records. The swap path performs bounded memory reads only. A
// worker later emits the records through the kernel message buffer/USB path;
// image bytes never enter the UFS log writer or any other storage path.
#define H872_MAX_RECORDS 32768U
#define H872_RECORD_BYTES 12U
#define H872_EXPORT_RECORDS_PER_STEP 1024U
#define H872_USB_RING_BYTES 65536U
struct H872FrameHeader {
    uint32_t version, flags, records, max_records, omitted;
    uint64_t boot_token, time_us, swap_seq, request, surface;
    uint32_t surface_id, width, height, source_format, source_stride, target_stride;
    uint32_t source_nonblack, target_nonblack;
    uint32_t source_bbox[4], target_bbox[4];
    uint32_t source_crc32, target_crc32, record_crc32;
};
alignas(16) static uint8_t gH872Records[H872_MAX_RECORDS * H872_RECORD_BYTES];
static uint8_t gH872UsbRing[H872_USB_RING_BYTES];
static volatile uint32_t gH872UsbWrite,gH872UsbRead;
static H872FrameHeader gH872Header;
static volatile uint32_t gH872State; /* 0 idle, 1 capturing, 2 ready, 3 exporting, 4 done, 5 failed */
static uint32_t gH872ExportIndex;static volatile uint32_t gH872HeaderQueued,gH872EndQueued;
extern "C" uint64_t native_ufs_boot_token(void) __attribute__((weak_import));
extern "C" uint64_t native_legacy_probe_now_us(void);
extern "C" unsigned native_legacy_swap_seq(void);
static uint32_t h872Crc32(const uint8_t *data,uint32_t length) {
    uint32_t crc=0xffffffffU;
    for(uint32_t i=0;i<length;++i){crc^=data[i];for(unsigned bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320U&(0U-(crc&1U)));}
    return ~crc;
}
static inline void h872Put16(uint8_t *p,uint16_t value){p[0]=(uint8_t)value;p[1]=(uint8_t)(value>>8);}
static inline void h872Put32(uint8_t *p,uint32_t value){p[0]=(uint8_t)value;p[1]=(uint8_t)(value>>8);p[2]=(uint8_t)(value>>16);p[3]=(uint8_t)(value>>24);}
extern "C" void native_legacy_frame_pair_capture(const volatile void *source,uint64_t sourceBytes,
    uint64_t sourceStride,const volatile void *target,uint64_t targetBytes,uint64_t targetStride,
    uint32_t width,uint32_t height,uint32_t sourceFormat,uint64_t requestToken,
    uint64_t surfaceToken,uint32_t surfaceId) {
    uint32_t expected=0;
    if(!__atomic_compare_exchange_n(&gH872State,&expected,1U,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
    if(!source || !target || !width || !height || width>16384 || height>16384 ||
       !native_legacy_surface_bounds(width,height,sourceStride,sourceBytes,sourceBytes) ||
       !native_legacy_surface_bounds(width,height,targetStride,targetBytes,targetBytes)) {
        __atomic_store_n(&gH872State,5U,__ATOMIC_RELEASE);return;
    }
    const volatile uint8_t *src=static_cast<const volatile uint8_t *>(source);
    const volatile uint8_t *dst=static_cast<const volatile uint8_t *>(target);
    uint32_t stored=0,omitted=0,sourceCount=0,targetCount=0;
    uint32_t sminx=width,sminy=height,smaxx=0,smaxy=0,dminx=width,dminy=height,dmaxx=0,dmaxy=0;
    for(uint32_t y=0;y<height;++y) {
        const volatile uint8_t *sr=src+(uint64_t)y*sourceStride;
        const volatile uint8_t *dr=dst+(uint64_t)y*targetStride;
        for(uint32_t x=0;x<width;++x) {
            const uint64_t off=(uint64_t)x*4U;
            const uint32_t s=(uint32_t)sr[off]|((uint32_t)sr[off+1]<<8)|((uint32_t)sr[off+2]<<16)|((uint32_t)sr[off+3]<<24);
            const uint32_t d=(uint32_t)dr[off]|((uint32_t)dr[off+1]<<8)|((uint32_t)dr[off+2]<<16)|((uint32_t)dr[off+3]<<24);
            const bool sn=(s&0x00ffffffU)!=0,dnn=(d&0x00ffffffU)!=0;
            if(sn){++sourceCount;if(x<sminx)sminx=x;if(y<sminy)sminy=y;if(x>smaxx)smaxx=x;if(y>smaxy)smaxy=y;}
            if(dnn){++targetCount;if(x<dminx)dminx=x;if(y<dminy)dminy=y;if(x>dmaxx)dmaxx=x;if(y>dmaxy)dmaxy=y;}
            if(!sn && !dnn)continue;
            if(stored<H872_MAX_RECORDS) {
                uint8_t *r=gH872Records+(uint64_t)stored*H872_RECORD_BYTES;
                h872Put16(r,(uint16_t)x);h872Put16(r+2,(uint16_t)y);h872Put32(r+4,s);h872Put32(r+8,d);++stored;
            } else ++omitted;
        }
    }
    H872FrameHeader h{};
    h.version=1;h.flags=omitted?1U:0U;h.records=stored;h.max_records=H872_MAX_RECORDS;h.omitted=omitted;
    h.boot_token=(&native_ufs_boot_token && native_ufs_boot_token)?native_ufs_boot_token():0;
    h.time_us=native_legacy_probe_now_us();h.swap_seq=native_legacy_swap_seq();h.request=requestToken;h.surface=surfaceToken;
    h.surface_id=surfaceId;h.width=width;h.height=height;h.source_format=sourceFormat;
    h.source_stride=(uint32_t)sourceStride;h.target_stride=(uint32_t)targetStride;
    h.source_nonblack=sourceCount;h.target_nonblack=targetCount;
    h.source_bbox[0]=sminx;h.source_bbox[1]=sminy;h.source_bbox[2]=smaxx;h.source_bbox[3]=smaxy;
    h.target_bbox[0]=dminx;h.target_bbox[1]=dminy;h.target_bbox[2]=dmaxx;h.target_bbox[3]=dmaxy;
    uint32_t scr=0xffffffffU,tcr=0xffffffffU;
    for(uint32_t i=0,at=0;i<stored;++i,at+=H872_RECORD_BYTES) {
        for(uint32_t k=0;k<8;++k){scr^=gH872Records[at+k];for(unsigned bit=0;bit<8;++bit)scr=(scr>>1)^(0xedb88320U&(0U-(scr&1U)));}
        for(uint32_t k=0;k<4;++k){tcr^=gH872Records[at+k];for(unsigned bit=0;bit<8;++bit)tcr=(tcr>>1)^(0xedb88320U&(0U-(tcr&1U)));}
        for(uint32_t k=8;k<12;++k){tcr^=gH872Records[at+k];for(unsigned bit=0;bit<8;++bit)tcr=(tcr>>1)^(0xedb88320U&(0U-(tcr&1U)));}
    }
    h.source_crc32=~scr;h.target_crc32=~tcr;h.record_crc32=h872Crc32(gH872Records,stored*H872_RECORD_BYTES);
    gH872ExportIndex=0;gH872Header=h;
    __atomic_store_n(&gH872State,2U,__ATOMIC_RELEASE);
}
extern "C" int native_legacy_frame_pair_pending(void) {
    const uint32_t state=__atomic_load_n(&gH872State,__ATOMIC_ACQUIRE);
    return state==2U || state==3U;
}
static bool h872RingPush(const char *line,uint32_t length) {
    if(!line || !length || length>65535U)return false;
    const uint32_t write=__atomic_load_n(&gH872UsbWrite,__ATOMIC_RELAXED);
    const uint32_t read=__atomic_load_n(&gH872UsbRead,__ATOMIC_ACQUIRE);
    const uint32_t need=2U+length;
    if(H872_USB_RING_BYTES-(write-read)<need)return false;
    const uint8_t size[2]={(uint8_t)length,(uint8_t)(length>>8)};
    for(uint32_t i=0;i<2U;++i)gH872UsbRing[(write+i)%H872_USB_RING_BYTES]=size[i];
    for(uint32_t i=0;i<length;++i)gH872UsbRing[(write+2U+i)%H872_USB_RING_BYTES]=(uint8_t)line[i];
    __atomic_store_n(&gH872UsbWrite,write+need,__ATOMIC_RELEASE);
    return true;
}
extern "C" uint32_t native_legacy_frame_pair_usb_read(uint8_t *out,uint32_t capacity) {
    if(!out || capacity<3U)return 0;
    const uint32_t read=__atomic_load_n(&gH872UsbRead,__ATOMIC_RELAXED);
    const uint32_t write=__atomic_load_n(&gH872UsbWrite,__ATOMIC_ACQUIRE);
    if(write-read<3U)return 0;
    const uint32_t length=(uint32_t)gH872UsbRing[read%H872_USB_RING_BYTES]|
        ((uint32_t)gH872UsbRing[(read+1U)%H872_USB_RING_BYTES]<<8);
    if(!length || write-read<2U+length || length>capacity)return 0;
    for(uint32_t i=0;i<length;++i)out[i]=gH872UsbRing[(read+2U+i)%H872_USB_RING_BYTES];
    __atomic_store_n(&gH872UsbRead,read+2U+length,__ATOMIC_RELEASE);
    return length;
}
extern "C" int native_legacy_frame_pair_export(unsigned budget) {
    uint32_t expected=2U;
    if(__atomic_compare_exchange_n(&gH872State,&expected,3U,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) {
        gH872ExportIndex=0;gH872HeaderQueued=0;gH872EndQueued=0;
    } else if(expected!=3U) return 0;
    char line[640];
    if(!gH872HeaderQueued) {
        int n=snprintf(line,sizeof line,"NATIVE_H872_FRAME_HEADER: v=%u boot=%llx seq=%llu time_us=%llu request=0x%llx surface=0x%llx surface_id=%u width=%u height=%u source_format=%08x source_stride=%u target_stride=%u source_nonblack=%u target_nonblack=%u source_bbox=%u,%u-%u,%u target_bbox=%u,%u-%u,%u records=%u max=%u omitted=%u source_crc=%08x target_crc=%08x record_crc=%08x flags=%u\n",
            gH872Header.version,(unsigned long long)gH872Header.boot_token,(unsigned long long)gH872Header.swap_seq,
            (unsigned long long)gH872Header.time_us,(unsigned long long)gH872Header.request,(unsigned long long)gH872Header.surface,
            gH872Header.surface_id,gH872Header.width,gH872Header.height,gH872Header.source_format,gH872Header.source_stride,
            gH872Header.target_stride,gH872Header.source_nonblack,gH872Header.target_nonblack,
            gH872Header.source_bbox[0],gH872Header.source_bbox[1],gH872Header.source_bbox[2],gH872Header.source_bbox[3],
            gH872Header.target_bbox[0],gH872Header.target_bbox[1],gH872Header.target_bbox[2],gH872Header.target_bbox[3],
            gH872Header.records,gH872Header.max_records,gH872Header.omitted,gH872Header.source_crc32,gH872Header.target_crc32,
            gH872Header.record_crc32,gH872Header.flags);
        if(n<=0 || (uint32_t)n>=sizeof line || !h872RingPush(line,(uint32_t)n))return 0;
        gH872HeaderQueued=1;
    }
    if(!budget)budget=H872_EXPORT_RECORDS_PER_STEP;
    while(gH872ExportIndex<gH872Header.records) {
        uint32_t count=gH872Header.records-gH872ExportIndex;if(count>16U)count=16U;
        const uint8_t *records=gH872Records+(uint64_t)gH872ExportIndex*H872_RECORD_BYTES;
        char hex[16U*H872_RECORD_BYTES*2U+1U];static const char digits[]="0123456789abcdef";
        for(uint32_t i=0;i<count*H872_RECORD_BYTES;++i){hex[i*2]=digits[records[i]>>4];hex[i*2+1]=digits[records[i]&15U];}
        hex[count*H872_RECORD_BYTES*2U]=0;
        int n=snprintf(line,sizeof line,"NATIVE_H872_FRAME_DATA: offset=%u count=%u crc=%08x data=%s\n",
            gH872ExportIndex,count,h872Crc32(records,count*H872_RECORD_BYTES),hex);
        if(n<=0 || (uint32_t)n>=sizeof line || !h872RingPush(line,(uint32_t)n))break;
        gH872ExportIndex+=count;
        if(budget<=count)break;
        budget-=count;
    }
    if(gH872ExportIndex>=gH872Header.records && !gH872EndQueued) {
        int n=snprintf(line,sizeof line,"NATIVE_H872_FRAME_END: status=%s records=%u omitted=%u source_crc=%08x target_crc=%08x record_crc=%08x\n",
            gH872Header.flags?"truncated":"ok",gH872Header.records,gH872Header.omitted,
            gH872Header.source_crc32,gH872Header.target_crc32,gH872Header.record_crc32);
        if(n<=0 || (uint32_t)n>=sizeof line || !h872RingPush(line,(uint32_t)n))return 0;
        gH872EndQueued=1;__atomic_store_n(&gH872State,4U,__ATOMIC_RELEASE);return 1;
    }
    return 0;
}
// The life of every accepted swap, from the kernel's side: validated (the client submitted it), offered to the GPU copy (or started on the CPU),
// and retired. Times are microseconds since boot; the last 64 are kept.
struct SwapEvent {uint64_t submitted,offered,done;uint32_t number;};
static SwapEvent swapEvents[64];static uint32_t swapEventCount;
extern "C" unsigned native_legacy_swap_seq(void){return swapEventCount;}
extern "C" uint64_t native_legacy_probe_now_us(void){return probeNowUs();}
extern "C" void native_legacy_swap_stage(unsigned stage) {
    const uint64_t now=probeNowUs();
    uint32_t total=swapEventCount;
    if(stage==0) {
        SwapEvent &e=swapEvents[total%64];e={now,0,0,total+1};swapEventCount=total+1;return;
    }
    uint32_t first=total>64?total-64:0;
    for(uint32_t i=first;i<total;++i) {
        SwapEvent &e=swapEvents[i%64];
        if(stage==1 && !e.offered && !e.done){e.offered=now;return;}
        if(stage==2 && !e.done){e.done=now;if(!e.offered)e.offered=now;return;}
    }
}
extern "C" unsigned native_legacy_swap_timeline(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
    uint32_t total=swapEventCount,first=total>40?total-40:0;
    for(uint32_t i=first;i<total && at+90<cap;++i) {
        const SwapEvent &e=swapEvents[i%64];
        uint64_t previous=i>first?swapEvents[(i-1)%64].submitted:e.submitted;
        at+=snprintf(out+at,cap-at,"W%u t=%llu.%03llus +%llums offer=%lldms done=%lldms\n",e.number,(unsigned long long)(e.submitted/1000000),
            (unsigned long long)((e.submitted/1000)%1000),(unsigned long long)((e.submitted-previous)/1000),
            e.offered?(long long)((e.offered-e.submitted)/1000):-1LL,e.done?(long long)((e.done-e.submitted)/1000):-1LL);
    }
    return at;
}
// The display refresh tick (NativeLegacyDisplay, sheng-vsync): vsync messages sent, arms, idle stops, late ticks, starts, refresh
// properties reported at that rate, and the rate.
static volatile uint64_t vsyncEvents[6];
static volatile unsigned vsyncHz;
extern "C" void native_legacy_vsync_counts(unsigned *hz,
    unsigned long long *sent, unsigned long long *arms,
    unsigned long long *idle)
{
    *hz = vsyncHz;
    *sent = (unsigned long long)vsyncEvents[1];
    *arms = (unsigned long long)vsyncEvents[0];
    *idle = (unsigned long long)vsyncEvents[2];
}
void native_legacy_vsync_observed(unsigned event,unsigned hz) {
    if(event<6)vsyncEvents[event]=vsyncEvents[event]+1;
    vsyncHz=hz;
    // H734: live trigger print. The retirement gate (completed%600) goes silent exactly when
    // the swap chain stalls, which turns a real trigger into an ambiguous absence. Print from the
    // timer path itself: start once, late and idle rate-limited, ticks on a fixed rate. Three-state
    // accounting: registration lives in the selector-72 arms counter, trigger in these LIVE rows,
    // observation (what the compositor saw) in the existing d0/srv rows elsewhere.
    if(event==0)IOLog("NATIVE_LEGACY: vsync LIVE arm sent=%llu hz=%u\n",(unsigned long long)vsyncEvents[1],hz);
    else if(event==4)IOLog("NATIVE_LEGACY: vsync LIVE start hz=%u arms=%llu\n",hz,(unsigned long long)vsyncEvents[0]);
    else if(event==1 && vsyncEvents[1]%600==1)IOLog("NATIVE_LEGACY: vsync LIVE tick sent=%llu hz=%u\n",(unsigned long long)vsyncEvents[1],hz);
    else if(event==2 && vsyncEvents[2]%16==1)IOLog("NATIVE_LEGACY: vsync LIVE idle sent=%llu arms=%llu\n",(unsigned long long)vsyncEvents[1],(unsigned long long)vsyncEvents[0]);
    else if(event==3 && vsyncEvents[3]%100==1)IOLog("NATIVE_LEGACY: vsync LIVE late sent=%llu\n",(unsigned long long)vsyncEvents[1]);
}extern "C" unsigned native_legacy_prepare_report(char *out,unsigned cap) {
    return snprintf(out,cap,"prepare calls=%u failures=%u retried=%u max_attempts=%u waited_ms=%llu vsync hz=%u sent=%llu arms=%llu idle=%llu late=%llu start=%llu refresh=%llu",
        native_legacy_prepare_calls,native_legacy_prepare_failures,native_legacy_prepare_retried,native_legacy_prepare_max_attempts,
        (unsigned long long)(native_legacy_prepare_wait_us/1000),vsyncHz,(unsigned long long)vsyncEvents[1],(unsigned long long)vsyncEvents[0],
        (unsigned long long)vsyncEvents[2],(unsigned long long)vsyncEvents[3],(unsigned long long)vsyncEvents[4],(unsigned long long)vsyncEvents[5]);
}
/* H730 (STATUS 453): the H729 join was keyed on the bound render port and
 * that port only ever showed WidgetRenderer generations, so the key moved to
 * the runtime-tracked SpringBoard pid: task.c's ctxreq observer records the
 * destination port object of the newest 0x9d0a(132B) SEND from the tracked
 * SpringBoard pid, whether that port equals the bound render port at that
 * instant, and the send/deliver/dequeue stages followed on THAT port. These
 * volatile globals come from the kernel proper (same prelinked image). */
extern "C" volatile unsigned long long native_ctxreq_sb_send_seq;
extern "C" volatile unsigned long long native_ctxreq_sb_send_ms;
extern "C" volatile unsigned long long native_ctxreq_sb_port;
extern "C" volatile unsigned long long native_ctxreq_sb_deliver_count;
extern "C" volatile unsigned long long native_ctxreq_sb_deliver_ms;
extern "C" volatile unsigned long long native_ctxreq_sb_deliver_tid;
extern "C" volatile unsigned long long native_ctxreq_sb_dequeue_count;
extern "C" volatile unsigned long long native_ctxreq_sb_requests;
extern "C" volatile unsigned long long native_ctxreq_sb_bound_hits;
extern "C" volatile unsigned long long native_ctxreq_sb_other_ports;
extern "C" void native_ctxreq_dump(unsigned);
void native_legacy_swap_validation_observed(bool accepted,unsigned reason,const void *request,const void *surface) {
    /* H722: attribute the swap submitter. The validation runs on the submitting
     * client thread (the accept-dump note above), so current_proc here names
     * who handed each frame, including the surface-less reason=5 accepts. */
    proc_t caller=current_proc();int cpid=caller?proc_pid(caller):0;char ccomm[24]="?";
    if(cpid>0){proc_name(cpid,ccomm,sizeof ccomm);ccomm[sizeof(ccomm)-1]=0;}
    IOLog("NATIVE_LEGACY: swap validate accepted=%d reason=%u pid=%d comm=%s sb s=%llu@%llu p=%llx d=%llu@%llu/%llu r=%llu n=%llu/%llu/%llu\n",accepted,reason,cpid,ccomm,(unsigned long long)native_ctxreq_sb_send_seq,(unsigned long long)native_ctxreq_sb_send_ms,(unsigned long long)native_ctxreq_sb_port,(unsigned long long)native_ctxreq_sb_deliver_count,(unsigned long long)native_ctxreq_sb_deliver_ms,(unsigned long long)native_ctxreq_sb_deliver_tid,(unsigned long long)native_ctxreq_sb_dequeue_count,(unsigned long long)native_ctxreq_sb_requests,(unsigned long long)native_ctxreq_sb_bound_hits,(unsigned long long)native_ctxreq_sb_other_ports);
    if(accepted)native_legacy_swap_stage(0);
    if(accepted)native_legacy_swap_accepted_count=native_legacy_swap_accepted_count+1;
    else {native_legacy_swap_rejected_count=native_legacy_swap_rejected_count+1;recordRejectedSwap(reason,request,surface);}
    native_legacy_swap_validation_calls=native_legacy_swap_validation_calls+1;
    native_legacy_swap_validation_result=accepted;native_legacy_swap_validation_reason=reason;
    native_legacy_swap_request=(uintptr_t)request;native_legacy_swap_surface=(uintptr_t)surface;
    native_legacy_swap_validation_checkpoint(accepted,reason,request,surface);
}
// Time of the pixel copy into the scanout buffer (counter ticks): swaps completed, last/maximum/sum, for the banner.
volatile uint64_t native_legacy_copy_n,native_legacy_copy_last,native_legacy_copy_max,native_legacy_copy_sum,native_legacy_copy_bytes_last,native_legacy_copy_bytes_sum;
void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes) {
    native_legacy_copy_bytes_last=bytes;native_legacy_copy_bytes_sum=native_legacy_copy_bytes_sum+bytes;
    native_legacy_copy_n=native_legacy_copy_n+1;native_legacy_copy_last=ticks;native_legacy_copy_sum=native_legacy_copy_sum+ticks;
    if(ticks>native_legacy_copy_max)native_legacy_copy_max=ticks;
}
__attribute__((noinline)) void native_legacy_transfer_observed(IOReturn status,const void *request,uint64_t bytes) {
    IOLog("NATIVE_LEGACY: transfer status=%x bytes=%llu\n",(unsigned)status,(unsigned long long)bytes);
    native_legacy_transfer_calls=native_legacy_transfer_calls+1;
    if(status==kIOReturnSuccess)native_legacy_swap_stage(2);
    native_legacy_transfer_status=status;native_legacy_transfer_request=(uintptr_t)request;native_legacy_transfer_bytes=bytes;
    // H116: the console is about to be overwritten by the client frame, so flush
    // the first successful transfer and then one every 16 frames.
    if(native_log_flush_hook && status==kIOReturnSuccess &&
       (native_legacy_transfer_calls==1 || (native_legacy_transfer_calls%16)==0))native_log_flush_hook();
    if(status!=kIOReturnSuccess && boot_progress_stage) {
        char message[120];snprintf(message,sizeof(message),"DISPLAY COPY FAILED status=%08x prepare=%u tries=%u",
          (unsigned)status,native_legacy_prepare_reason,native_legacy_prepare_attempts);
        boot_progress_stage(message);
    }
}
bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height) {
    return gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter,display,memory,stride,width,height);
}
void native_legacy_gpu_fallback_observed(int status) {
    native_legacy_gpu_last_status=(uint32_t)status;native_legacy_gpu_fallbacks=native_legacy_gpu_fallbacks+1;
}
/* H776: latch + CPU tally live here (STATUS 597). Presented generation is
 * read straight off the display object next to the existing retirement audit,
 * so the trigger is the real completion event, not swap acceptance. */
extern "C" volatile uint32_t native_overlay_retired;
extern "C" volatile uint32_t native_cpu_seen_mask;
extern "C" void native_console_panel_handover(void);
extern "C" void native_cpu_observe_here(void);

__attribute__((noinline)) void native_legacy_retirement_observed(IOService *display) {
    const unsigned char *bytes=reinterpret_cast<const unsigned char *>(display);
    uint64_t current=0,pending=0;uint32_t completed=0,presented=0,frames=0;
    memcpy(&current,bytes+5472,8);memcpy(&pending,bytes+5480,8);
    memcpy(&completed,bytes+5820,4);memcpy(&presented,bytes+5824,4);memcpy(&frames,bytes+252,4);
    /* H701 (STATUS 408): the generations are read anyway; print them so
     * "retired but never presented" is visible in the stream itself. */
    IOLog("NATIVE_LEGACY: retirement observed done=%u presented=%u frames=%u\n",completed,presented,frames);
    /* H722: vsync tick audit. arms/sent/idle are the refresh-timer event
     * counters (LegacyDisplayProbe); arms stays 0 while no client registered
     * via selector 72, independent of the sheng-vsync boot arg. */
    if(completed%600==0){unsigned hz=0;unsigned long long sent=0,arms=0,idle=0;
        native_legacy_vsync_counts(&hz,&sent,&arms,&idle);
        IOLog("NATIVE_LEGACY: vsync hz=%u arms=%llu sent=%llu idle=%llu at=%u\n",hz,arms,sent,idle,completed);
        native_ctxreq_dump(completed);}
    native_cpu_observe_here();
    if(!native_overlay_retired && presented && completed){
        native_overlay_retired=1;
        native_console_panel_handover();
        IOLog("NATIVE_OVERLAY: panel handed over done=%u presented=%u frames=%u\n",completed,presented,frames);
    }
    native_legacy_retired_current=current;native_legacy_retired_pending=pending;
    native_legacy_retired_generation=completed;native_legacy_presented_generation=presented;native_legacy_retired_frames=frames;
    native_legacy_retirement_calls=native_legacy_retirement_calls+1;
}
// The display object's properties as they are now (the registration copy above predates setDisplayRefreshProperties and the rest): for the
// UFS log. Returns the bytes written (NUL-terminated).
extern "C" unsigned native_legacy_properties_now(char *out,unsigned cap) {
    if(!out || !cap)return 0;
    out[0]=0;
    IOService *display=reinterpret_cast<IOService *>(native_legacy_object);
    if(!display)return 0;
    OSSerialize *xml=OSSerialize::withCapacity(8192);
    unsigned size=0;
    if(xml && display->serializeProperties(xml)) {
        size=xml->getLength();if(size>=cap)size=cap-1;
        memcpy(out,xml->text(),size);out[size]=0;
    }
    OSSafeReleaseNULL(xml);
    return size;
}
void native_legacy_registration_observed(IOService *display) {
    IOLog("NATIVE_LEGACY: registerService object=%p\n",display);
    native_legacy_registration_calls=native_legacy_registration_calls+1;
    OSSerialize *xml=OSSerialize::withCapacity(2048);
    if(xml && display->serializeProperties(xml)) {
        unsigned size=xml->getLength();if(size>=sizeof(native_legacy_properties))size=sizeof(native_legacy_properties)-1;
        memcpy(native_legacy_properties,xml->text(),size);native_legacy_properties[size]=0;native_legacy_properties_length=size;
    }
    OSSafeReleaseNULL(xml);
}
void native_legacy_client_enter(task_t task,uint32_t type) {
    proc_t proc=task?(proc_t)get_bsdtask_info(task):nullptr;
    int pid=proc?proc_pid(proc):0;
    if(pid)proc_name(pid,native_legacy_client_comm,sizeof(native_legacy_client_comm));
    IOLog("NATIVE_LEGACY: client enter pid=%d comm=%s type=%u\n",pid,native_legacy_client_comm,type);native_journal_add(6,(uint32_t)pid,type,0,0,0,native_legacy_client_comm);
    native_legacy_client_calls=native_legacy_client_calls+1;native_legacy_client_task=(uintptr_t)task;
    native_legacy_client_type=type;native_legacy_client_pid=pid;
    // H116: the display client is open; write the log before the console can be
    // replaced by the first client frame.
    if(native_log_flush_hook)native_log_flush_hook();
}
// Every framebuffer user client seen (object, pid), with what it does: the original client's vtable is copied and two entries (externalMethod, slot 168,
// and registerNotificationPort(port,type,refCon), slot 175) are pointed at wrappers that count and forward to the original function. The original code
// is not touched; only this object's vptr names the copy. XNU's ARM64 vptr points at slot 0 (the original code dispatches with ldr x8,[vptr,#slot*8]).
enum {kSeenClients=8,kSelectors=96,kRegEvents=8,kVtableSlots=256};
struct ClientStat {
    uintptr_t object;int pid;uint32_t calls,fails,fixups;uint32_t selector_calls[kSelectors],selector_fails[kSelectors],selector_status[kSelectors];
    unsigned regs;struct {uint32_t type;uint64_t port;uint32_t ref,status;} reg[kRegEvents];
    unsigned sel3_shown;uint64_t sel6_first[3],sel6_last[3];uint32_t sel6_distinct;uint64_t sel6_seen[8][3];uint32_t sel6_calls[8],sel6_fails[8],sel6_status[8];
    uint32_t seq_count;struct {uint32_t a,b,c,status,done,presented;} seq[24];
    uintptr_t original_external,original_register;
};
static ClientStat seenClients[kSeenClients];static unsigned seenClientCount;
typedef IOReturn (*ExternalFn)(IOUserClient *,uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *);
typedef IOReturn (*RegisterFn)(IOUserClient *,mach_port_t,UInt32,UInt32);
static ClientStat *statFor(IOUserClient *client) {
    for(unsigned i=0;i<seenClientCount;++i)if(seenClients[i].object==(uintptr_t)client)return &seenClients[i];
    return nullptr;
}
// H163: the geometry handshake happens through these selectors. The old trace
// printed only the status and stopped after 16 calls per client, so the log
// could not say what backboardd received (display size, display area, frame
// info) or whether it ever asked for a swap. Keep the whole trajectory:
// mode/geometry selectors are traced for their first five calls each.
static bool tracedSelector(uint32_t selector) {
    switch(selector) {
        case 3:case 4:case 5:case 6:case 7:case 8:case 28:case 29:
            /* H319: 22/33 are unimplemented and answer 0; trace them so the arguments show
             * whether CA is asking for the swap contract through one of them. */
        case 22:case 33:
        case 57:case 72:case 74:case 79:case 83:return true;
        default:return false;
    }
}
static IOReturn wrappedExternal(IOUserClient *client,uint32_t selector,IOExternalMethodArguments *args,IOExternalMethodDispatch *dispatch,OSObject *target,void *ref) {
    ClientStat *stat=statFor(client);
    /* H863: snapshot the audited original dispatch identity before the call.
     * 21H461's user client resolves its provider at +0xd8; selector 4/5 were
     * returning success without reaching NativeLegacyDisplay::validateSwap.
     * Keep this comparison pointer-only: do not dereference target/provider,
     * which may belong to another service. */
    const uintptr_t h863_target=(uintptr_t)target;
    const uintptr_t h863_dispatch=(uintptr_t)dispatch;
    const uintptr_t h863_ref=(uintptr_t)ref;
    uintptr_t h863_provider=0;
    if(client)memcpy(&h863_provider,reinterpret_cast<const unsigned char *>(client)+0xd8,sizeof(h863_provider));
    IOReturn status=stat?reinterpret_cast<ExternalFn>(stat->original_external)(client,selector,args,dispatch,target,ref):kIOReturnNotAttached;
    // H164: the reference port's display client (ios-sweet 0046) answers every
    // selector it does not implement with success and zeroed outputs; a bare
    // kIOReturnUnsupported from this family left backboardd without a display.
    // Mirror that policy here, in front of the unchanged original method.
    if(status==kIOReturnUnsupported) {
        if(args) {
            if(args->scalarOutput) {
                for(uint32_t i=0;i<args->scalarOutputCount;++i)args->scalarOutput[i]=0;
            }
            if(args->structureOutput && !args->structureOutputDescriptor && args->structureOutputSize)
                bzero(args->structureOutput,args->structureOutputSize);
        }
        status=kIOReturnSuccess;
        if(stat) {
            if(stat->fixups<24) {
                struct thread *fx_kt=current_thread();
                IOLog("NATIVE_LEGACY: client fixup pid=%d tid=%llu selector=%u unsupported->0\n",
                      stat->pid,fx_kt?(unsigned long long)thread_tid(fx_kt):0ULL,selector);
            }
            ++stat->fixups;
        }
    }
    if(stat) {
        if(selector==6 && args && args->scalarInput && args->scalarInputCount>=3) {
            const uint64_t *in=args->scalarInput;
            if(!stat->sel6_distinct && !stat->sel6_first[0] && !stat->sel6_first[1])memcpy(stat->sel6_first,in,sizeof stat->sel6_first);
            memcpy(stat->sel6_last,in,sizeof stat->sel6_last);
            int at=-1;
            for(unsigned k=0;k<stat->sel6_distinct && k<8;++k)if(!memcmp(stat->sel6_seen[k],in,24))at=(int)k;
            if(at<0 && stat->sel6_distinct<8){at=(int)stat->sel6_distinct++;memcpy(stat->sel6_seen[at],in,24);}
            if(stat->seq_count<24){
                auto &e=stat->seq[stat->seq_count++];e.a=(uint32_t)in[0];e.b=(uint32_t)in[1];e.c=(uint32_t)in[2];e.status=(uint32_t)status;
                const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
                e.done=e.presented=0;if(object){memcpy(&e.done,object+5820,4);memcpy(&e.presented,object+5824,4);}
            }
            if(at>=0){++stat->sel6_calls[at];if(status)++stat->sel6_fails[at];stat->sel6_status[at]=(uint32_t)status;}
        }
        ++stat->calls;if(status)++stat->fails;
        if(selector<kSelectors){++stat->selector_calls[selector];if(status)++stat->selector_fails[selector];stat->selector_status[selector]=(uint32_t)status;}
        native_journal_add(7,(uint32_t)stat->pid,selector,(uint32_t)status,0,0,nullptr);
        uint32_t seen=selector<kSelectors?stat->selector_calls[selector]:0;
        if((selector==4 || selector==5) && seen<=4) {
            struct thread *h863_kt=current_thread();
            const unsigned h863_cpu=(unsigned)cpu_number();
            const unsigned long long h863_out=(args&&args->scalarOutput&&args->scalarOutputCount)?args->scalarOutput[0]:0;
            IOLog("NATIVE_H863_DISPATCH: pid=%d tid=%llu cpu=%u selector=%u status=%x client=%p target=%p dispatch=%p ref=%p provider=%p native=%p target_match=%u provider_match=%u out0=%llx val=%u xf=%u fr=%u\n",
                  stat->pid,h863_kt?(unsigned long long)thread_tid(h863_kt):0ULL,h863_cpu,selector,(unsigned)status,
                  (void*)client,(void*)h863_target,(void*)h863_dispatch,(void*)h863_ref,(void*)h863_provider,
                  (void*)(uintptr_t)native_legacy_object,
                  (h863_target && h863_target==native_legacy_object)?1u:0u,
                  (h863_provider && h863_provider==native_legacy_object)?1u:0u,
                  h863_out,(unsigned)native_legacy_swap_validation_calls,(unsigned)native_legacy_transfer_calls,
                  (unsigned)native_legacy_retired_frames);
        }
        if(tracedSelector(selector) && seen<=4) {
            uint64_t in0=0,in1=0,in2=0,out0=0,out1=0,out2=0;
            uint32_t inc=args?args->scalarInputCount:0,outc=args?args->scalarOutputCount:0;
            if(args && args->scalarInput) {
                in0=args->scalarInput[0];
                if(inc>1)in1=args->scalarInput[1];
                if(inc>2)in2=args->scalarInput[2];
            }
            if(args && args->scalarOutput) {
                out0=args->scalarOutput[0];
                if(outc>1)out1=args->scalarOutput[1];
                if(outc>2)out2=args->scalarOutput[2];
            }
            struct thread *io_kt=current_thread();
            IOLog("NATIVE_LEGACY: client io pid=%d tid=%llu kt=%p selector=%u status=%x in=%llx,%llx,%llx ni=%u out=%llx,%llx,%llx no=%u struct=%llu\n",
                  stat->pid,io_kt?(unsigned long long)thread_tid(io_kt):0ULL,(void*)io_kt,selector,(unsigned)status,
                  (unsigned long long)in0,(unsigned long long)in1,(unsigned long long)in2,(unsigned)inc,
                  (unsigned long long)out0,(unsigned long long)out1,(unsigned long long)out2,(unsigned)outc,
                  args?(unsigned long long)args->structureOutputSize:0ULL);
        }
        /* H723 (STATUS 441): the old gating (traced-selector io rows at
         * seen<=4, short rows only while calls<16) left backboardd's 16-call
         * sequence unreconstructable. Every call now gets an ordinal seq row
         * until a 64-call budget per client, and selector 72 (vsync client
         * registration) always arrives visibly inside its first four calls. */
        /* H747J: GetLayerDefaultSurface reject census - on any failing selector 3,
         * print the selector-registry snapshot (calls/fails/last status) so the
         * rejection can be read against what DID happen on this connection.
         * Pure existing-state readout; no derefs of foreign objects. */
        if(selector==3 && status && stat->sel3_shown<2) {
            ++stat->sel3_shown;
            char cb[220];
            const uint32_t inc=args?(uint32_t)args->scalarInputCount:0;
            const uint32_t outc=args?(uint32_t)args->scalarOutputCount:0;
            int off=snprintf(cb,sizeof cb,"sel3 reject status=%x in=%llx,%llx outc=%u out0=%llx",
                (unsigned)status,
                (unsigned long long)(args&&args->scalarInput&&inc>0?args->scalarInput[0]:0),
                (unsigned long long)(args&&args->scalarInput&&inc>1?args->scalarInput[1]:0),
                outc,
                (unsigned long long)(args&&args->scalarOutput&&outc>0?args->scalarOutput[0]:0));
            const unsigned show[]={0,3,4,5,6,7,8};
            for(unsigned q=0;q<7 && off<(int)sizeof(cb)-24;++q)
                off+=snprintf(cb+off,sizeof(cb)-off," s%u:%u/%u/%x",show[q],
                    (unsigned)(show[q]<kSelectors?stat->selector_calls[show[q]]:0),
                    (unsigned)(show[q]<kSelectors?stat->selector_fails[show[q]]:0),
                    (unsigned)(show[q]<kSelectors?stat->selector_status[show[q]]:0));
            IOLog("NATIVE_LEGACY: %s\n",cb);
        }
        if(selector==72 && seen<=4) {
            struct thread *a72_kt=current_thread();
            IOLog("NATIVE_LEGACY: client sel72 arrive pid=%d n=%u tid=%llu status=%x\n",
                  stat->pid,(unsigned)stat->calls,a72_kt?(unsigned long long)thread_tid(a72_kt):0ULL,(unsigned)status);
        }
        if(selector==88 && seen<=4) {
            /* H749: the native s_map_display_type reply is the value CA uses to decide
             * whether this display can carry timing (all zero on our port).  Log the
             * scalar contract GUARDED, exactly like the sel3 census. */
            const unsigned inc2=args?args->scalarInputCount:0,outc2=args?args->scalarOutputCount:0;
            IOLog("NATIVE_LEGACY: sel88 io in=%llx,%llx outc=%u out0=%llx out1=%llx status=%x\n",
                (unsigned long long)(inc2>0&&args->scalarInput?args->scalarInput[0]:0),
                (unsigned long long)(inc2>1&&args->scalarInput?args->scalarInput[1]:0),
                outc2,
                (unsigned long long)(outc2>0&&args->scalarOutput?args->scalarOutput[0]:0),
                (unsigned long long)(outc2>1&&args->scalarOutput?args->scalarOutput[1]:0),
                (unsigned)status);
            static bool propsDumped;
            if(!propsDumped){
                propsDumped=true;
                char pb[4096];unsigned len=native_legacy_properties_now(pb,sizeof pb);
                IOLog("NATIVE_LEGACY_PROPS: len=%u\n",len);
                for(unsigned o=0;o<len;o+=256){unsigned n=len-o<256?len-o:256;char line[257];memcpy(line,pb+o,n);line[n]=0;IOLog("NATIVE_LEGACY_PROPS: off=%u %s\n",o,line);}
            }
        }
        if(stat->calls<=64) {
            struct thread *sq_kt=current_thread();
            IOLog("NATIVE_LEGACY: client seq pid=%d n=%u tid=%llu selector=%u status=%x\n",
                  stat->pid,(unsigned)stat->calls,sq_kt?(unsigned long long)thread_tid(sq_kt):0ULL,selector,(unsigned)status);
        } else if(stat->calls==65) {
            IOLog("NATIVE_LEGACY: client seq pid=%d n=%u capped\n",stat->pid,(unsigned)stat->calls);
        }
    }
    return status;
}
static IOReturn wrappedRegister(IOUserClient *client,mach_port_t port,UInt32 type,UInt32 refCon) {
    ClientStat *stat=statFor(client);
    IOReturn status=stat?reinterpret_cast<RegisterFn>(stat->original_register)(client,port,type,refCon):kIOReturnNotAttached;
    if(stat && stat->regs<kRegEvents){auto &e=stat->reg[stat->regs++];e.type=type;e.port=(uint64_t)(uintptr_t)port;e.ref=refCon;e.status=(uint32_t)status;}
    if(stat && stat->regs<=4)
        IOLog("NATIVE_LEGACY: reg pid=%d type=%u ref=%x status=%x port=%llx\n",
              stat->pid,type,refCon,(unsigned)status,(unsigned long long)(uintptr_t)port);
    return status;
}
static void interpose(IOUserClient *client,int pid) {
    if(seenClientCount>=kSeenClients)return;
    ClientStat &stat=seenClients[seenClientCount];
    memset(&stat,0,sizeof stat);
    uintptr_t *vtable=*reinterpret_cast<uintptr_t **>(client);
    uintptr_t *copy=static_cast<uintptr_t *>(IOMalloc(kVtableSlots*sizeof(uintptr_t)));
    if(!copy)return;
    memcpy(copy,vtable,kVtableSlots*sizeof(uintptr_t));
    stat.object=(uintptr_t)client;stat.pid=pid;stat.original_external=copy[168];stat.original_register=copy[175];
    copy[168]=(uintptr_t)&wrappedExternal;copy[175]=(uintptr_t)&wrappedRegister;
    ++seenClientCount;
    *reinterpret_cast<uintptr_t **>(client)=copy;
}
// The display object's state words the original wait selector tests (offsets 5832..5864, as dwords), for the log.
extern "C" unsigned native_legacy_state_words(char *out,unsigned cap) {
    out[0]=0;
    const unsigned char *object=reinterpret_cast<const unsigned char *>(native_legacy_object);
    if(!object)return 0;
    unsigned at=snprintf(out,cap,"d+5808:");
    for(unsigned o=5808;o<5872 && at+16<cap;o+=4){uint32_t v;memcpy(&v,object+o,4);at+=snprintf(out+at,cap-at," %x",v);}
    return at;
}
extern "C" unsigned native_legacy_client_stats(uint32_t *clients,uint32_t *calls,uint32_t *fails,
    uint32_t *sel6,uint32_t *regs,uint32_t *swap3,uint32_t *swap4,uint32_t *swap5) {
    uint32_t n=0,c=0,f=0,s6=0,r=0,a3=0,a4=0,a5=0;
    for(unsigned i=0;i<seenClientCount;++i) {
        const ClientStat &s=seenClients[i];
        ++n;c+=s.calls;f+=s.fails;s6+=s.selector_calls[6];r+=s.regs;
        a3+=s.selector_calls[3];a4+=s.selector_calls[4];a5+=s.selector_calls[5];
    }
    if(clients)*clients=n;if(calls)*calls=c;if(fails)*fails=f;if(sel6)*sel6=s6;
    if(regs)*regs=r;if(swap3)*swap3=a3;if(swap4)*swap4=a4;if(swap5)*swap5=a5;
    return n;
}
extern "C" unsigned native_legacy_clients_dump(char *out,unsigned cap) {
    unsigned at=0;out[0]=0;
    for(unsigned c=0;c<seenClientCount && at+120<cap;++c) {
        const ClientStat &s=seenClients[c];
        at+=snprintf(out+at,cap-at,"C%u pid=%d comm=%s calls=%u fails=%u regs=%u",c,s.pid,native_legacy_client_comm,s.calls,s.fails,s.regs);
        for(unsigned r=0;r<s.regs && r<kRegEvents && at+60<cap;++r)
            at+=snprintf(out+at,cap-at," reg(t%u,p%llx,r%x)=%x",s.reg[r].type,(unsigned long long)s.reg[r].port,s.reg[r].ref,s.reg[r].status);
        at+=snprintf(out+at,cap-at,"\n");
        for(unsigned k=0;k<s.sel6_distinct && k<8 && at+100<cap;++k)
            at+=snprintf(out+at,cap-at,"  sel6 args %llx %llx %llx: %u calls %u fails last %x\n",(unsigned long long)s.sel6_seen[k][0],(unsigned long long)s.sel6_seen[k][1],(unsigned long long)s.sel6_seen[k][2],s.sel6_calls[k],s.sel6_fails[k],s.sel6_status[k]);
        for(unsigned k=0;k<s.seq_count && at+90<cap;++k)
            at+=snprintf(out+at,cap-at,"  s6#%u %x %x %x -> %x [5820]=%x [5824]=%x\n",k,s.seq[k].a,s.seq[k].b,s.seq[k].c,s.seq[k].status,s.seq[k].done,s.seq[k].presented);
        unsigned n=0;
        for(unsigned sel=0;sel<kSelectors && at+40<cap;++sel) {
            if(!s.selector_calls[sel])continue;
            if(!n)at+=snprintf(out+at,cap-at,"  sel");
            at+=snprintf(out+at,cap-at," %u:%u/%u/%x",sel,s.selector_calls[sel],s.selector_fails[sel],s.selector_status[sel]);
            if(++n%6==0)at+=snprintf(out+at,cap-at,"\n  sel");
        }
        if(n)at+=snprintf(out+at,cap-at,"\n");
    }
    for(unsigned i=0;i<4&&at+110<cap;++i)if(acceptThreads[i].thread)
        at+=snprintf(out+at,cap-at,"\n  AT tid=%llu pid=%d r=%u comm=%s cnt=%llu first_us=%llu last_us=%llu",
            (unsigned long long)acceptThreads[i].tid,acceptThreads[i].pid,acceptThreads[i].resolved,acceptThreads[i].comm,
            (unsigned long long)acceptThreads[i].count,(unsigned long long)acceptThreads[i].first_us,(unsigned long long)acceptThreads[i].last_us);
    if(acceptThreadOverflow&&at+48<cap)at+=snprintf(out+at,cap-at,"\n  AT overflow=%llu",(unsigned long long)acceptThreadOverflow);
    return at;
}
void native_legacy_client_observed(IOReturn status,IOUserClient *client) {
    IOLog("NATIVE_LEGACY: client observed status=%x client=%p\n",(unsigned)status,client);
    if(client && !status)interpose(client,native_legacy_client_pid);
    native_legacy_client_status=status;native_legacy_client_object=(uintptr_t)client;
    if(client)strlcpy(native_legacy_client_class,client->getMetaClass()->getClassName(),sizeof(native_legacy_client_class));
    native_legacy_client_checkpoint();
}
__attribute__((noinline)) bool native_legacy_gop_mapping_observed(IOService *object,IOMemoryMap *mapping,uint32_t width,uint32_t height) {
    if((uintptr_t)object!=native_legacy_object)panic("NativeLegacyDisplay: wrong mapping owner");
    native_legacy_gop_map=(uintptr_t)mapping;native_legacy_gop_virtual=mapping->getVirtualAddress();
    native_legacy_gop_physical=mapping->getPhysicalAddress();native_legacy_gop_bytes=mapping->getLength();
    native_legacy_gop_width=width;native_legacy_gop_height=height;
    if(boot_progress_pulse_anchor && !diagnosticAnchorMapping) {
        PE_Video anchorVideo={};
        if(!PE_current_console(&anchorVideo) && anchorVideo.v_depth==32 &&
           anchorVideo.v_rowBytes<=65536 &&
           anchorVideo.v_width==width && anchorVideo.v_height==height &&
           anchorVideo.v_baseAddr==mapping->getPhysicalAddress() && !anchorVideo.v_rotate) {
            mapping->retain();
            if(boot_progress_pulse_anchor(mapping->getVirtualAddress(),mapping->getLength(),width,height,
                (unsigned)anchorVideo.v_rowBytes))diagnosticAnchorMapping=mapping;
            else mapping->release();
        }
    }
    native_legacy_gop_mapping_checkpoint();
    unsigned enabled=0;PE_parse_boot_argn("offline-legacy-unit-scale",&enabled,sizeof(enabled));
    if(!enabled)return true;
    native_legacy_unit_scale_calls=native_legacy_unit_scale_calls+1;native_legacy_unit_scale_status=1;
    unsigned phase=native_legacy_phase_from_boot_args();
    PE_Video video={};
    // H161: name every reason the unit-scale policy can be skipped; the policy used
    // to return silently, so the log could not tell "not published" from "not used".
    bool rangeOk=enabled>=1 && enabled<=3;
    bool phaseOk=phase==4;
    bool consoleBusy=PE_current_console(&video)!=0;
    bool geometryOk=video.v_width==width && video.v_height==height && !video.v_rotate;
    bool physicalOk=mapping->getPhysicalAddress()==video.v_baseAddr;
    if(!rangeOk || !phaseOk || unitScaleChosen || consoleBusy || !geometryOk || !physicalOk) {
        IOLog("NATIVE_LEGACY: unit-scale rejected enabled=%u phase=%u used=%u console=%u geom=%u phys=%u w=%u/%u h=%u/%u\n",
              enabled,phase,unitScaleChosen?1:0,consoleBusy?1:0,geometryOk?1:0,physicalOk?1:0,
              (unsigned)video.v_width,(unsigned)width,(unsigned)video.v_height,(unsigned)height);
        return false;
    }
    // Explicit offline UI policy: `enabled` actual GOP scanout pixels per logical
    // point in each direction (1 = native pixels). This is not physical pixel density,
    // panel timing, an Apple device identity or a synthesized mode list.
    unitScaleChosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    if(!unitScaleChosen || !publishOrMatchWord(unitScaleChosen,"display-scale",enabled,unitScaleAdded) ||
       !publishOrMatchWord(unitScaleChosen,"display-rotation",video.v_rotate,unitRotationAdded)) {
        IOLog("NATIVE_LEGACY: unit-scale publish failed chosen=%p scale_added=%u rot_added=%u\n",
              unitScaleChosen,unitScaleAdded?1:0,unitRotationAdded?1:0);
        finishUnitScalePolicy(false);return false;
    }
    OSData *scale=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-scale"));
    OSData *rotation=OSDynamicCast(OSData,unitScaleChosen->getProperty("display-rotation"));
    uint32_t actualScale=0,actualRotation=0;
    if(!scale || !rotation || scale->getLength()!=4 || rotation->getLength()!=4) {
        IOLog("NATIVE_LEGACY: unit-scale readback missing scale=%p rotation=%p\n",
              scale,rotation);
        finishUnitScalePolicy(false);return false;
    }
    memcpy(&actualScale,scale->getBytesNoCopy(),4);memcpy(&actualRotation,rotation->getBytesNoCopy(),4);
    native_legacy_chosen_scale=actualScale;native_legacy_chosen_rotation=actualRotation;
    native_legacy_unit_scale_status=actualScale==enabled && actualRotation==video.v_rotate?0:2;
    IOLog("NATIVE_LEGACY: unit-scale status=%d requested=%u chosen=%u rot=%u\n",
          native_legacy_unit_scale_status,enabled,actualScale,actualRotation);
    if(native_legacy_unit_scale_status){finishUnitScalePolicy(false);return false;}
    return true;
}
__attribute__((noreturn,noinline)) void native_legacy_backend_guard(unsigned slot,void *object,void *caller) {
    native_legacy_guard_slot=slot;native_legacy_guard_object=(uintptr_t)object;native_legacy_guard_caller=(uintptr_t)caller;
    panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u PM=%u swap=%u/%u copy=%08x bytes=%llu retire=%u handoff=%u/%u",
      slot,(uint64_t)(uintptr_t)caller,native_legacy_stage,native_legacy_pm_stage,
      native_legacy_swap_validation_result,native_legacy_swap_validation_reason,
      (unsigned)native_legacy_transfer_status,native_legacy_transfer_bytes,native_legacy_retirement_calls,
      native_legacy_prepare_reason,native_legacy_prepare_attempts);
}
void native_legacy_display_probe(void);
/* -undefined error kernel link: provide a WEAK DEFAULT and let NativeTouchSyna
 * override it when linked (weak-undefined references are not tolerated). */
void native_legacy_display_probe(void) {
    // The registration path and optional original-userclient inspection both
    // reach this boot-thread entry. Run class constructors only once; a second
    // postModLoad would attempt to register the same metaclasses again.
    native_h869_probe_diag[0]=native_h869_probe_diag[0]+1;
    if(native_legacy_stage){native_h869_probe_diag[1]=native_h869_probe_diag[1]+1;return;}
    IOLog("NATIVE_LEGACY: probe enter\n");
    native_legacy_stage=1;
    // The original family must be loaded before this subclass registers its
    // metaclass and publishes the provider. DinnerABC's working CPU path does
    // the same prerequisite explicitly.
    kern_return_t familyStatus=OSKextLoadKextWithIdentifier("com.apple.iokit.IOMobileGraphicsFamily");
    native_h869_probe_diag[2]=(uint32_t)familyStatus;
    if(familyStatus){native_legacy_meta_status=familyStatus;native_h869_probe_diag[24]=1;IOLog("NATIVE_LEGACY: family load status=%d\n",familyStatus);native_legacy_display_checkpoint();return;}
    // H168: only when asked. IOGPUFamily must be loaded first; its metaclasses
    // are the parent of the accelerator class this kmod also registers.
    unsigned accelerator=0;PE_parse_boot_argn("offline-accelerator",&accelerator,sizeof(accelerator));
    kern_return_t iogpuStatus=-1;
    if(accelerator==1) {
        iogpuStatus=OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
        IOLog("NATIVE_LEGACY: iogpu load status=%d accelerator=%u\n",iogpuStatus,accelerator);
    }
    /* H782: touch arming moved to bsd_init (patches/xnu/touch-init-hook.patch)
     * so the S3320 bring-up no longer depends on this display probe's staging or
     * its early returns (STATUS 617/626). */
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    native_h869_probe_diag[3]=handle?1:0;
    IOLog("NATIVE_LEGACY: preModLoad handle=%p\n",handle);
    if(!handle){native_h869_probe_diag[24]=2;native_legacy_display_checkpoint();return;}
    native_legacy_display_static_init();native_gop_presenter_static_init();
    if(accelerator==1 && iogpuStatus==0)native_a540_accelerator_static_init();
    native_legacy_meta_status=OSMetaClass::postModLoad(handle);
    native_h869_probe_diag[4]=(uint32_t)native_legacy_meta_status;
    IOLog("NATIVE_LEGACY: postModLoad status=%d\n",native_legacy_meta_status);
    if(native_legacy_meta_status){native_h869_probe_diag[24]=3;native_legacy_display_checkpoint();return;}
    if(accelerator==1 && iogpuStatus==0) {
        int accel=native_a540_accelerator_probe();
        IOLog("NATIVE_LEGACY: accelerator publish=%d\n",accel);
    }
    PE_Video video={};native_legacy_stage=2;
    IOLog("NATIVE_LEGACY: before PE_current_console\n");
    int consoleStatus=PE_current_console(&video);native_h869_probe_diag[5]=(uint32_t)consoleStatus;
    bool videoValid=!consoleStatus && video.v_baseAddr && video.v_width && video.v_height && video.v_depth==32
        && !video.v_rotate && video.v_width<=16384 && video.v_height<=16384
        && video.v_rowBytes>=video.v_width*4 && video.v_rowBytes<=UINT64_MAX/video.v_height;
    native_h869_probe_diag[6]=videoValid?1:0;
    if(!videoValid){native_h869_probe_diag[24]=4;native_legacy_display_checkpoint();return;}
    IOLog("NATIVE_LEGACY: video base=%llx %lux%lu depth=%lu display=%lu\n",(unsigned long long)video.v_baseAddr,(unsigned long)video.v_width,(unsigned long)video.v_height,(unsigned long)video.v_depth,(unsigned long)video.v_display);
    IOService *display=native_legacy_display_allocate();native_legacy_object=(uintptr_t)display;
    native_h869_probe_diag[8]=display?1:0;
    IOLog("NATIVE_LEGACY: alloc=%p\n",display);
    if(!display){native_h869_probe_diag[24]=5;native_legacy_display_checkpoint();return;}
    native_legacy_object_size=display->getMetaClass()->getClassSize();
    native_legacy_parent_match=(display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") && display->metaCast("IOService"));
    native_legacy_stage=3;native_legacy_init_result=display->init();
    native_h869_probe_diag[9]=native_legacy_init_result?1:0;
    IOLog("NATIVE_LEGACY: init=%d size=%u parent=%u\n",native_legacy_init_result,native_legacy_object_size,native_legacy_parent_match);
    if(native_legacy_init_result)display->setProperty("NativeSandboxGrantProcess","backboardd");
    if(native_legacy_init_result){
        publishRegistryWord64(display,"IOFBDependentID",1);
        publishRegistryWord32(display,"IOFBDependentIndex",0);
    }
    unsigned phase=native_legacy_phase_from_boot_args();native_h869_probe_diag[7]=phase;
    if(native_legacy_init_result && (phase==2 || phase==3 || phase==4)) {
        // IOSurface matches the real IOBSD resource, published by bsd_autoconf.
        // Retain this actual object until that normal lifecycle boundary.
        native_boot_flags |= 0x10000000U;
        pendingLegacyDisplay=display;native_h869_probe_diag[10]=1;native_h869_probe_diag[25]|=2;return;
    }
    native_h869_probe_diag[24]=6;
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_legacy_display_checkpoint();
}
void native_legacy_display_late_probe(void);
extern void native_hid_input_probe(void);
extern void native_keystore_probe(void);
extern void native_touch_probe(void);
extern void sheng_cpufreq_probe(void);
extern void sheng_gpu_power_probe(void);
extern void sheng_wifi_probe(void);
extern void sheng_adsp_probe(void);
extern void sheng_battery_probe(void);
extern void sheng_audio_probe(void);
extern void sheng_buttons_probe(void);
extern void sheng_backlight_probe(void);
extern "C" void sheng_dpu_probe(void);
void native_legacy_display_late_probe(void) {
    native_boot_flags |= 0x1000000U;
    native_h869_probe_diag[11]=native_h869_probe_diag[11]+1;
    IOLog("NATIVE_LEGACY: late probe enter\n");
    native_keystore_probe();
    sheng_cpufreq_probe();
    sheng_gpu_power_probe();
    native_touch_probe();
    sheng_wifi_probe();
    sheng_adsp_probe();
    sheng_battery_probe();
    sheng_audio_probe();
    sheng_buttons_probe();
    sheng_backlight_probe();
    sheng_dpu_probe();
    native_hid_input_probe();
    IOService *display=pendingLegacyDisplay;if(!display){native_h869_probe_diag[12]=native_h869_probe_diag[12]+1;native_h869_probe_diag[24]=7;return;}pendingLegacyDisplay=nullptr;
    native_boot_flags |= 0x20000000U;
    native_legacy_surface_status=OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    if(!native_legacy_surface_status)native_boot_flags|=0x10000U;
    OSDictionary *matching=IOService::nameMatching("IOCoreSurfaceRoot");
    // H146: retry up to 20 s before giving up on the surface root.
    IOService *surface=nullptr;
    for(unsigned attempt=0;matching && attempt<4 && !surface;attempt++) {
        surface=IOService::waitForMatchingService(matching,5000000000ULL);
        if(!surface)IOLog("NATIVE_LEGACY: IOSurface wait attempt=%u\n",attempt+1);
    }
    native_legacy_surface_found=surface!=nullptr;
    if(native_legacy_surface_found)native_boot_flags|=0x200000U;
    if(native_legacy_surface_found)native_boot_flags|=0x40000000U;
    if(!native_legacy_surface_found)native_boot_flags|=0x800000U;
    IOLog("NATIVE_LEGACY: IOSurface status=%d found=%u\n",native_legacy_surface_status,native_legacy_surface_found);OSSafeReleaseNULL(surface);OSSafeReleaseNULL(matching);
    PE_Video video={};
    int consoleStatus=PE_current_console(&video);native_h869_probe_diag[13]=(uint32_t)consoleStatus;
    bool consoleOk=!consoleStatus;
    if(consoleOk)native_boot_flags|=0x400000U;
    // H146: IOSurface is a swap-time dependency, not a discovery one.  Publish
    // the display even when the surface root is late, so backboardd can see it
    // (ios-sweet publishes AppleCLCD independently of IOSurface readiness).
    bool videoValid=consoleOk && video.v_baseAddr && video.v_width && video.v_height && video.v_depth==32
        && !video.v_rotate && video.v_width<=16384 && video.v_height<=16384
        && video.v_rowBytes>=video.v_width*4 && video.v_rowBytes<=UINT64_MAX/video.v_height;
    native_h869_probe_diag[14]=videoValid?1:0;native_h869_probe_diag[26]=native_legacy_surface_found?1:0;
    if(videoValid) {
        native_boot_flags|=0x80000000U;
        native_legacy_video_base=video.v_baseAddr;native_legacy_video_bytes=video.v_rowBytes*video.v_height;
        // A real firmware framebuffer resource, with addresses and extent
        // obtained from the actual GOP handoff. It has no invented compatible,
        // display list, panel timing, GPU/fence completion or vendor registers.
        native_legacy_stage=4;IOPlatformDevice *nub=new IOPlatformDevice;
        native_legacy_nub=(uintptr_t)nub;bool nubAttached=false,nubStarted=false,attached=false,started=false;
        IORegistryEntry *displayTreeParent=nullptr;bool dtAttached=false;
        IOService *parent=IOService::getResourceService();
        IODeviceMemory *memory=IODeviceMemory::withRange(video.v_baseAddr,video.v_rowBytes*video.v_height);
        OSArray *ranges=OSArray::withCapacity(1);
        bool nubInitialized=nub && memory && ranges && parent && nub->init();
        native_h869_probe_diag[16]=nubInitialized?1:0;
        if(nubInitialized) {
            ranges->setObject(memory);nub->setDeviceMemory(ranges);nub->setName("NativeGOPFramebuffer");
            // The IOMobileFramebuffer/CADisplay provider path expects the same
            // dependent-display identity words an Apple display node carries.
            publishRegistryWord64(nub,"IOFBDependentID",1);
            publishRegistryWord32(nub,"IOFBDependentIndex",0);
            // H164: the framework and MobileGestalt read the canvas geometry
            // from the display node, and the original getDotPitch answers from
            // the provider's "dot-pitch" word. Both are the real GOP panel
            // geometry; the pitch is the 5.5" 1080x1920 panel spec
            // (sqrt(1080^2+1920^2)/5.5 = 401 ppi).
            publishRegistryWord32(nub,"canvas-width",(uint32_t)video.v_width);
            publishRegistryWord32(nub,"canvas-height",(uint32_t)video.v_height);
            // H236fq: the original family reports the display in points as
            // pixels * 163 / dot-pitch, so the pitch selects the point size the
            // framework sees. Keep the panel value (401) by default and allow a
            // sweep through the boot argument without rebuilding.
            unsigned pitchArg=0;
            PE_parse_boot_argn("offline-legacy-dot-pitch",&pitchArg,sizeof pitchArg);
            if(pitchArg<20 || pitchArg>1000)pitchArg=401;
            publishRegistryWord32(nub,"dot-pitch",pitchArg);
            IOLog("NATIVE_LEGACY: dot-pitch=%u\n",pitchArg);
            nubAttached=nub->attach(parent);if(nubAttached)nubStarted=nub->start(parent);
            native_h869_probe_diag[17]=nubAttached?1:0;native_h869_probe_diag[18]=nubStarted?1:0;
            IOLog("NATIVE_LEGACY: nub attach=%d start=%d\n",nubAttached,nubStarted);
            if(nubStarted) {
                unsigned phase=native_legacy_phase_from_boot_args();native_h869_probe_diag[15]=phase;
                if(phase==4) {
                    // This is the actually implemented GOP display subsystem,
                    // attached to its real IOPlatformDevice memory resource.
                    // No Apple/vendor compatible or panel timing is supplied.
                    displayTreeParent=IORegistryEntry::fromPath("/arm-io",gIODTPlane);
                    const char type[]="display-subsystem";OSData *data=OSData::withBytes(type,sizeof(type));
                    if(displayTreeParent && data && nub->setProperty("device_type",data)) {
                        nub->setName("gop-display",gIODTPlane);dtAttached=nub->attachToParent(displayTreeParent,gIODTPlane);
                    }
                    OSSafeReleaseNULL(data);native_legacy_dt_attached=dtAttached;
                    native_h869_probe_diag[19]=dtAttached?1:0;if(dtAttached)native_h869_probe_diag[25]|=4;
                }
                if(phase==3) {
                    IOService *presenter=native_gop_presenter_create();bool presenterAttached=false;
                    if(presenter && presenter->init() && (presenterAttached=presenter->attach(nub)) && presenter->start(nub)) {
                        // Explicit own transport service only. The incomplete
                        // original framebuffer backend is never published.
                        activeGOPPresenter=presenter;activeGOPNub=nub;nub=nullptr;nubAttached=false;nubStarted=false;
                    } else {if(presenterAttached)presenter->detach(nub);OSSafeReleaseNULL(presenter);}
                } else {
                    SInt32 score=0;native_legacy_probe_match=(phase!=4 || dtAttached) && display->probe(nub,&score)==display;
                    native_h869_probe_diag[20]=native_legacy_probe_match?1:0;if(native_legacy_probe_match)native_h869_probe_diag[25]|=8;
                    if(native_legacy_probe_match)attached=display->attach(nub);
                    native_h869_probe_diag[21]=attached?1:0;if(attached)native_h869_probe_diag[25]|=16;
                    if(attached){display->setProperty("IOClass","IOMobileFramebufferLegacy");native_legacy_stage=5;native_h869_probe_diag[22]=native_h869_probe_diag[22]+1;started=display->start(nub);native_h869_probe_diag[23]=started?1:0;native_legacy_start_result=started;}
                    IOLog("NATIVE_LEGACY: phase=%u dt=%d probe=%u attach=%d start=%d reg=%u\n",phase,dtAttached,native_legacy_probe_match,attached,started,native_legacy_registration_calls);
                    if(started && phase==4) {
                        activeLegacyDisplay=display;activeGOPNub=nub;native_legacy_stage=10;
                        native_h869_probe_diag[24]=8;native_h869_probe_diag[25]|=32;
                        {
                            unsigned gpu=0;PE_parse_boot_argn("sheng-fb-gpu",&gpu,sizeof gpu);
                            if(gpu==1) {
                                IOService *handoff=native_gop_presenter_create();
                                // Not a child of the display subsystem's node: the original display code enumerates that node's children (int-075/077:
                                // SpringBoard found no display and crashed with the presenter attached there, registered or not).
                                IOService *home=IOService::getResourceService();
                                bool handoffAttached=false;
                                if(handoff && home)native_gop_presenter_set_source(handoff,nub);
                                if(handoff && home && handoff->init() && (handoffAttached=handoff->attach(home)) && handoff->start(home))gpuHandoffPresenter=handoff;
                                else {if(handoffAttached)handoff->detach(home);OSSafeReleaseNULL(handoff);}
                            }
                        }
                        finishUnitScalePolicy(true);
                        OSSafeReleaseNULL(displayTreeParent);
                        native_legacy_display_checkpoint();return;
                    }
                }
            }
        }
        native_legacy_stage=6;finishUnitScalePolicy(false);
        native_h869_probe_diag[24]=9;
        if(started)display->stop(nub);if(attached)display->detach(nub);
        if(dtAttached)nub->detachFromParent(displayTreeParent,gIODTPlane);
        if(nubStarted)nub->stop(parent);if(nubAttached)nub->detach(parent);
        OSSafeReleaseNULL(ranges);OSSafeReleaseNULL(memory);OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }
    if(native_h869_probe_diag[24]==0)native_h869_probe_diag[24]=10;
    native_legacy_stage=7;display->release();native_legacy_released=1;native_legacy_stage=8;
    native_h869_probe_diag[27]=1;
    native_legacy_display_checkpoint();
}
}
