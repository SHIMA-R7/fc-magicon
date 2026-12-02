#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "../power_guard.h"
#include "baseline/cart.h"
#include "video_cart.h"
#include "flash_audio.h"
#if FC_PLAYER_NATIVE_PCM
#include "native_pcm.h"
#endif
#if FC_PLAYER_FULL_TILES
#include "pico/bootrom.h"
#define FULL_TILES_WATCHDOG_MAGIC 0x46545744u
#endif
#include "fcpv.h"
#if FC_PLAYER_APU_STREAM
#include FC_APU_SCORE_HEADER
_Static_assert(sizeof apu_score[0]==14, "APU record must contain 12 values and a 2-byte mask");
_Static_assert(APU_SCORE_FRAMES>0, "APU score must not be empty");
#endif
#ifndef FC_FULL_TILES_MOVIE
#define FC_FULL_TILES_MOVIE 0
#endif
#ifndef FC_MEDIA_OFFSET
#define FC_MEDIA_OFFSET 0x00800000u
#endif
#if FC_REMOTE_DESKTOP
#include "desktop_usb.h"
#elif FC_REMOTE_WIFI
#include "wifi_transport.h"
#include "usb_update.h"
#endif
#if FC_PLAYER_AUDIO_LOG
#include "pico/stdio_usb.h"
#endif
#ifndef FC_PLAYER_A9_REMAP
#define FC_PLAYER_A9_REMAP 0
#endif
#if FC_PLAYER_BOOT_LOG
#include "hardware/pio.h"
extern volatile uint32_t stat_cpu,stat_ppu,stat_wr,diag_last_cpu_header;
static void boot_log(const char *phase) {
    printf("BOOT phase=%s sense=%u gpio=%012llX pc=%u,%u cpu=%lu wr=%lu header=%08lX io11=%02X io12=%02X\n",
        phase,gpio_get(46),(unsigned long long)gpio_get_all64(),
        pio_sm_get_pc(pio0,0),pio_sm_get_pc(pio1,0),
        (unsigned long)stat_cpu,(unsigned long)stat_wr,(unsigned long)diag_last_cpu_header,
        cart_video_diag_byte(0x11),cart_video_diag_byte(0x12));
}
#else
#define boot_log(phase) ((void)0)
#endif
static inline void player_led_put(bool value) {
#if !FC_PLAYER_A9_REMAP
    gpio_put(39,value);
#else
    (void)value; // GPIO39 is now the external A9 input.
#endif
}
#ifndef FC_PLAYER_CPU_WINDOW
#define FC_PLAYER_CPU_WINDOW 0
#endif
#if FC_PLAYER_PIN_AUDIT
#include "pin_audit.h"
#endif
#if FC_PLAYER_PALETTE_LOG || FC_PLAYER_NT_STRESS
#include "pico/stdio_usb.h"
#endif
#if FC_PLAYER_COLD_BOOT
#include "early_boot.h"
#include "hardware/structs/powman.h"
#include "hardware/regs/powman.h"
#endif

static void stop_with_code(unsigned code) {
#if FC_PLAYER_NATIVE_PCM
    native_pcm_stop();
#else
    flash_audio_stop();
#endif
    printf("PLAYER FAULT %u\n",code);
    for(;;) {
        boot_log("FAULT");
#if FC_PLAYER_BOOT_LOG
        cart_boot_log();
#endif
        printf("PLAYER FAULT %u\n",code);
        for(unsigned i=0;i<code;i++) {
            player_led_put(1);sleep_ms(100);player_led_put(0);sleep_ms(150);
        }
        sleep_ms(1000);
    }
}
static bool wait_for_vblank(void) {
#if FC_PLAYER_BOOT_LOG
    static uint64_t next_bus_report;
    if(time_us_64()>=next_bus_report) {
        printf("BUSMON cpu=%lu ppu=%lu wr=%lu vblank=%u pad1=%02X pad2=%02X pc=%u/%u sense=%u\n",
            (unsigned long)stat_cpu,(unsigned long)stat_ppu,(unsigned long)stat_wr,
            cart_video_vblank(),cart_video_diag_byte(0),cart_video_diag_byte(1),
            pio_sm_get_pc(pio0,0),pio_sm_get_pc(pio1,0),gpio_get(46));
        next_bus_report=time_us_64()+500000;
    }
#endif
    uint8_t before=cart_video_vblank();
    uint64_t start=time_us_64();
    while(cart_video_vblank()==before) {
        if(time_us_64()-start>2000000)return false;
        tight_loop_contents();
    }
    return true;
}
static const uint8_t *player_frame(const uint8_t *media,const fcpv_info *info,uint32_t index) {
#if FC_FULL_TILES_MOVIE
    static uint8_t unpacked[15456];
    if(info->packed_video) {
        if(!fcpv_unpack_frame(media,info,index,unpacked,sizeof unpacked))stop_with_code(2);
        return unpacked;
    }
#endif
    return media+info->video+(size_t)index*info->record;
}
#if FC_PLAYER_NT_STRESS
#if FC_PLAYER_ADDRESS_PROBE
#include "address_probe.h"
#endif
static void run_nt_stress(void) {
    static uint8_t reports[52][32];
    unsigned count=0,protocol_errors=0;
    uint64_t start=time_us_64();
    uint8_t status=0;
#if FC_PLAYER_ADDRESS_PROBE
    nt_address_probe address_pins={0};
    nt_address_probe_init();
#endif
#if FC_PLAYER_CPU_WINDOW
    uint8_t last_request=0;
#endif
#if FC_PLAYER_PIN_AUDIT
    pin_audit pins={0};
#endif
    while(time_us_64()-start<60000000u) {
#if FC_PLAYER_ADDRESS_PROBE
        nt_address_probe_poll(&address_pins);
#endif
#if FC_PLAYER_CPU_WINDOW
        uint8_t request=cart_video_diag_byte(0x73);
        if(request>=1 && request<=104 && request!=last_request) {
            if(request!=last_request+1)protocol_errors++;
            if(!cart_nt_cpu_source(request,cart_video_diag_byte(0x70),cart_video_diag_byte(0x71)))protocol_errors++;
            last_request=request;
        }
#endif
#if FC_PLAYER_PIN_AUDIT
        pin_audit_sample(&pins,gpio_get_all64());
#endif
        uint8_t sequence=cart_video_diag_byte(0x7e);
        if(sequence==count+1 && count<52) {
            __dmb();
            uint8_t *r=reports[count];
            for(unsigned i=0;i<32;i++)r[i]=cart_video_diag_byte(0x80+i);
            if(r[0]!=sequence || r[30]!=(FC_PLAYER_PAGE_SAMPLES?0xd5:FC_PLAYER_CPU_WINDOW?0xc5:0xa5))protocol_errors++;
            count++;cart_nt_stress_ack(sequence);
        }
        status=cart_video_readback_status();
        if(count==52 && (status==2 || status==3))break;
        tight_loop_contents();
    }
    bool complete=count==52 && (status==2 || status==3);
#if FC_PLAYER_ADDRESS_PROBE
    nt_address_probe_poll(&address_pins);
    pio_sm_set_enabled(pio1,0,false);pio_sm_set_enabled(pio1,1,false);
#endif
    stdio_init_all();
    for(;;) {
        if(stdio_usb_connected()) {
#if FC_PLAYER_ADDRESS_PROBE
            nt_address_probe_report(&address_pins);
#endif
#if FC_PLAYER_PIN_AUDIT
            printf("GLOG samples=%lu high=%012llX low=%012llX changed=%012llX\n",(unsigned long)pins.samples,(unsigned long long)pins.high,(unsigned long long)pins.low,(unsigned long long)pins.changed);
#endif
            printf("SLOG status=%u reports=%u complete=%u protocol_errors=%u\n",status,count,complete,protocol_errors);
            for(unsigned k=0;k<count;k++) {
                printf("S%02u ",k);
                for(unsigned i=0;i<32;i++)printf("%02X",reports[k][i]);
                printf("\n");
            }
        }
        unsigned pulses=!complete || protocol_errors?3:status==2?1:2;
        for(unsigned i=0;i<pulses;i++) {
            player_led_put(1);sleep_ms(150);player_led_put(0);sleep_ms(200);
        }
        sleep_ms(1000);
    }
}
#endif
int main(void) {
#if FC_PLAYER_FULL_TILES
    // Power-loss resets clear scratch[0] in power_guard.h. A stalled trial
    // instead returns to ROM USB recovery before enabling any external output.
    if(watchdog_caused_reboot() && watchdog_hw->scratch[0]==FULL_TILES_WATCHDOG_MAGIC) {
        watchdog_hw->scratch[0]=0;
        reset_usb_boot(0,0);
    }
#if FC_FULL_TILES_WATCHDOG_TEST
    // Bench-only recovery check, with the FC supply OFF. Interrupts are
    // disabled deliberately; the independent watchdog must reach ROM USB.
    watchdog_hw->scratch[0]=FULL_TILES_WATCHDOG_MAGIC;
    watchdog_enable(1000,true);
    save_and_disable_interrupts();
    for(;;)tight_loop_contents();
#endif
#endif
    cart_info_t cart;
    for(uint p=0;p<=46;p++) {
        if(p==39 && !FC_PLAYER_A9_REMAP)continue;
        gpio_init(p);gpio_set_dir(p,GPIO_IN);gpio_disable_pulls(p);
#if FC_PLAYER_COLD_BOOT
        gpio_set_oeover(p,GPIO_OVERRIDE_LOW);
#endif
    }
#if !FC_PLAYER_A9_REMAP
    gpio_init(39);gpio_set_dir(39,GPIO_OUT);
#endif
    vreg_set_voltage(VREG_VOLTAGE_1_20);
#if FC_PLAYER_COLD_BOOT
    // SDK2.3.1 already waits for VREG_UPDATE_IN_PROGRESS. Check regulation too,
    // replacing the old fixed10ms sleep. This is core VREG, not IOVDD monitoring.
    while(!(powman_hw->vreg_sts&POWMAN_VREG_STS_VOUT_OK_BITS))tight_loop_contents();
#else
    sleep_ms(10);
#endif
    set_sys_clock_khz(250000,true);
#if FC_PLAYER_COLD_BOOT
    // USB-first recovery is allowed while FC power sense is low. A real
    // standalone cold start keeps the early-response path free of USB delays.
    if(!gpio_get(46))stdio_init_all();
#if FC_REMOTE_WIFI
    update_completion_wait();
#endif
    cart_boot_prepare();
#if FC_PLAYER_DIRECT_BOOT
    // USB-first diagnostic: populate the final PRG before CPU PIO is enabled.
    const char *error=cart_load((const uint8_t *)"FCRD",4,&cart);
    if(error)panic("remote driver load failed");
#endif
#if FC_PLAYER_BOOT_LOG
    stdio_init_all(); // This diagnostic is tested with USB powered before FC ON.
#endif
#if FC_REMOTE_WIFI
    desktop_update_wait();
#endif
    boot_log("WAIT_POWER");
    fc_wait_power();fc_arm_power_guard();
    cart_boot_enable();
    boot_log("POWER_DETECTED");
    boot_log("BOOTSTRAP_ENABLED");
#endif
#if !FC_PLAYER_DIRECT_BOOT
    const char *error=cart_load((const uint8_t *)"FCRD",4,&cart);
    if(error)panic("remote driver load failed");
#endif
    boot_log("CART_LOADED");
#if !FC_PLAYER_COLD_BOOT
    bool usb_prepared=!gpio_get(46);
    if(usb_prepared)stdio_init_all(); // optional recovery while FC is off; no host wait
    fc_wait_power();fc_arm_power_guard();
#endif
#if FC_PLAYER_FULL_TILES
    watchdog_hw->scratch[0]=FULL_TILES_WATCHDOG_MAGIC;
    watchdog_enable(5000,true);
#endif
    cart_start();
    boot_log("CART_STARTED");
#if FC_PLAYER_NT_STRESS
    run_nt_stress(); // Rendering/audio/media staging are never started in this mode.
#endif
#if !FC_PLAYER_COLD_BOOT
    if(!usb_prepared)stdio_init_all();
#endif
    // Start the built-in driver before expensive media validation; no USB waits.
    if(!wait_for_vblank())stop_with_code(1);
    boot_log("VBLANK");
#if FC_PLAYER_BOOT_LOG && FC_PLAYER_COLD_BOOT
    cart_boot_log();
#endif
#if FC_PLAYER_FULL_TILES && !FC_FULL_TILES_MOVIE
    stdio_init_all();
    for(;;) {
        watchdog_update();
        printf("FULL_TILES static vblank=%u\n",cart_video_vblank());
        cart_full_tiles_log();
        sleep_ms(1000);
    }
#endif
#if FC_REMOTE_DESKTOP
    // Keep the proven bus bootstrap; enable USB only after the FC driver runs.
    desktop_usb_run();
#endif
#if FC_REMOTE_WIFI
    desktop_host_init();
#endif
    const uint8_t *media=(const uint8_t *)(XIP_BASE+FC_MEDIA_OFFSET);
    fcpv_info info;
    if(!fcpv_parse(media,PICO_FLASH_SIZE_BYTES-FC_MEDIA_OFFSET,&info) ||
       fcpv_crc32(media+64,info.total-64)!=info.crc) {
        // Remain on the built-in screen without touching audio or bad pointers.
        stop_with_code(2);
    }
#if FC_PLAYER_START_BUTTON
    // The 6502 driver shifts A..Right into bits 7..0; START is bit 4.
    // Require release first, so a button held through boot cannot auto-start.
    while(cart_video_diag_byte(0)&0x10u)
        if(!wait_for_vblank())stop_with_code(1);
    while(!(cart_video_diag_byte(0)&0x10u))
        if(!wait_for_vblank())stop_with_code(1);
#endif
    if(info.full_tiles != (bool)FC_FULL_TILES_MOVIE)stop_with_code(2);
    if(!cart_video_stage(player_frame(media,&info,0)))panic("initial frame busy");
    boot_log("FRAME_STAGED");
    uint64_t staged_at=time_us_64();
    while(cart_video_pending()) {
        if(time_us_64()-staged_at>2000000)stop_with_code(3);
        tight_loop_contents();
    }
#if FC_PLAYER_READBACK
    // Freeze the first record: expected data remains unchanged throughout readback.
    uint64_t check_started=time_us_64();
    uint8_t status;
#if FC_PLAYER_FRAME_READBACK
    uint32_t checked=0;
    player_led_put(1);
    for(;;) {
#endif
    while((status=cart_video_readback_status())!=2 && status!=3 && status!=4) {
        if(time_us_64()-check_started>10000000)stop_with_code(6);
        tight_loop_contents();
    }
#if FC_PLAYER_FRAME_READBACK
        if(status!=2 || ++checked==info.frames)break;
        if(!cart_video_stage(media+info.video+(size_t)checked*info.record))stop_with_code(5);
        uint64_t next_staged=time_us_64();
        while(cart_video_pending()) {
            if(time_us_64()-next_staged>2000000)stop_with_code(5);
            tight_loop_contents();
        }
        check_started=time_us_64();
    }
#endif
    // Green means a match; mismatch colour is red for NT, blue for CHR.
#if FC_PLAYER_PALETTE_LOG
    // Start USB only after the final test result; never during its bus accesses.
    uint8_t actual[16],expected[16];
    __dmb();
    for(unsigned i=0;i<16;i++) {
        actual[i]=cart_video_diag_byte(0x30+i);
        expected[i]=cart_video_diag_byte(0x40+i);
    }
    uint32_t result_frame=checked==info.frames?checked-1:checked;
    const uint8_t *target=media+info.video+(size_t)result_frame*info.record+5120;
    uint16_t nt_offset=cart_video_diag_byte(0x50)|((uint16_t)cart_video_diag_byte(0x51)<<8);
    uint16_t nt_errors=cart_video_diag_byte(0x21)|((uint16_t)cart_video_diag_byte(0x22)<<8);
    uint8_t nt_valid=cart_video_diag_byte(0x54)==1;
    uint8_t nt_actual=cart_video_diag_byte(0x52),nt_expected=cart_video_diag_byte(0x53);
    uint8_t nt_target=nt_valid && nt_offset<1024 ? target[-1024+(int)nt_offset] : 0;
    stdio_init_all();
#endif
    for(;;) {
#if FC_PLAYER_PALETTE_LOG
        if(stdio_usb_connected()) {
            printf("NLOG valid=%u offset=%04X target=%02X expected=%02X actual=%02X errors=%u\n",nt_valid,nt_offset,nt_target,nt_expected,nt_actual,nt_errors);
            printf("PLOG status=%u frame=%lu palette_errors=%u\n",status,(unsigned long)result_frame,cart_video_diag_byte(0x23));
            for(unsigned i=0;i<16;i++)printf("P%02u target=%02X expected=%02X actual=%02X\n",i,target[i],expected[i],actual[i]);
        }
#endif
        unsigned pulses=status==2?1:status==4?3:2;
        for(unsigned i=0;i<pulses;i++) {
            player_led_put(1);sleep_ms(150);player_led_put(0);sleep_ms(200);
        }
        sleep_ms(1000);
    }
#endif
#if FC_PLAYER_AUDIO_LOG
    // Preserve the successful cold-bootstrap path, including the uninstrumented
    // CPU responder. Start USB only after the first frame has been committed,
    // and before the audio refill deadline begins.
    stdio_init_all();
#endif
#if FC_PLAYER_APU_STREAM
    const uint64_t apu_started=time_us_64();
    uint32_t apu_frame=UINT32_MAX;
    bool apu_silenced=false;
    const uint8_t silence[14]={0xb0,0,0xf8,0xb0,0,0xf8,0x80,0,0xf8,0x30,4,0xf8,0xff,
#if FC_PLAYER_APU_DMC
        0x4f
#else
        0x0f
#endif
    };
#elif FC_PLAYER_NATIVE_PCM
    if(!native_pcm_start(media+info.audio,info.samples,info.rate,info.adpcm))stop_with_code(4);
#else
    flash_audio_start_encoded(media+info.audio,info.samples,info.rate,info.adpcm);
#endif
    boot_log("AUDIO_STARTED");
    uint32_t frame=1;
#if FC_PLAYER_AUDIO_LOG
    uint64_t next_audio_log=time_us_64()+1000000;
#endif
    for(;;) {
#if FC_REMOTE_WIFI
        update_poll();
        while (update_quiesced) update_poll();
#endif
#if FC_FULL_TILES_MOVIE
        watchdog_update();
#endif
#if FC_PLAYER_APU_STREAM
        uint64_t elapsed=time_us_64()-apu_started;
        uint32_t played=(uint32_t)(elapsed*info.rate/1000000u);
        uint32_t wanted=(uint32_t)(elapsed*APU_SCORE_RATE_NUM/(1000000ull*APU_SCORE_RATE_DEN));
        if(!cart_apu_pending()) {
            if(wanted<APU_SCORE_FRAMES && wanted!=apu_frame) {
                uint8_t snapshot[14];
                memcpy(snapshot,apu_score[wanted],sizeof snapshot);
                // Preserve dirty writes across any frames skipped while the FC
                // was still consuming the previous snapshot.
                uint16_t mask=0;
                uint32_t first=(apu_frame==UINT32_MAX)?0:apu_frame+1;
                for(uint32_t f=first;f<=wanted;f++)
                    mask|=(uint16_t)apu_score[f][12]|((uint16_t)apu_score[f][13]<<8);
                snapshot[12]=(uint8_t)mask;snapshot[13]=(uint8_t)(mask>>8);
                if(cart_apu_stage(snapshot))apu_frame=wanted;
            } else if(wanted>=APU_SCORE_FRAMES && !apu_silenced) {
                if(cart_apu_stage(silence))apu_silenced=true;
            }
        }
#elif FC_PLAYER_NATIVE_PCM
        uint32_t played=native_pcm_poll();
        if(native_pcm_faulted())stop_with_code(4);
#else
        uint32_t played=flash_audio_poll();
        if(flash_audio_faulted())stop_with_code(4);
#endif
        if(cart_video_pending() && time_us_64()-staged_at>500000)stop_with_code(5);
        if(frame<info.frames && !cart_video_pending() && fcpv_frame_due(&info,frame,played)) {
            if(cart_video_stage(player_frame(media,&info,frame))) {
                frame++;staged_at=time_us_64();player_led_put(!gpio_get(39));
            }
        }
        // Last picture stays displayed; the audio ring is filled with silence at EOF.
#if FC_PLAYER_AUDIO_LOG
        if(time_us_64()>=next_audio_log) {
            next_audio_log=time_us_64()+1000000;
            if(stdio_usb_connected()) {
#if FC_PLAYER_APU_STREAM
                printf("APU frame=%lu/%u ticks=%lu pending=%u silent=%u\n",(unsigned long)apu_frame,APU_SCORE_FRAMES,(unsigned long)cart_apu_ticks(),cart_apu_pending(),apu_silenced);
                printf("PLAY frame=%lu/%lu samples=%lu pending=%u vblank=%u\n",(unsigned long)frame,(unsigned long)info.frames,(unsigned long)played,cart_video_pending(),cart_video_vblank());
#else
#if FC_PLAYER_NATIVE_PCM
                printf("NATIVE_PCM out=%lu input_played=%lu running=%u\n",(unsigned long)native_pcm_output_samples(),(unsigned long)played,native_pcm_running);
                printf("DAC_CHECK writes=%lu errors=%lu last=%04lX\n",(unsigned long)native_pcm_dac_writes,(unsigned long)native_pcm_dac_errors,(unsigned long)native_pcm_last_error);
                static uint32_t hashes_printed;
                while(hashes_printed<native_pcm_hash_count) {
                    printf("DAC_HASH n=%lu hash=%08lX\n",(unsigned long)((hashes_printed+1)*65536u),(unsigned long)native_pcm_hashes[hashes_printed]);hashes_printed++;
                }
#else
                flash_audio_log();
#endif
#if FC_FULL_TILES_MOVIE
                printf("PLAY full frame=%lu/%lu samples=%lu pending=%u vblank=%u\n",(unsigned long)frame,(unsigned long)info.frames,(unsigned long)played,cart_video_pending(),cart_video_vblank());
#endif
#endif
            }
        }
#endif
        tight_loop_contents();
    }
}
