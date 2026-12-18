/* Native MIDI parser / four-voice optimization regression tests. */
#define _POSIX_C_SOURCE 200809L
#include "midi_core.h"
#include "project.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/wait.h>
#include <sys/stat.h>

static void u32be(FILE *f, unsigned v) {
    fputc((v >> 24) & 255, f);
    fputc((v >> 16) & 255, f);
    fputc((v >> 8) & 255, f);
    fputc(v & 255, f);
}
static void start_song(FILE *f, unsigned n) {
    fwrite("MThd", 1, 4, f); u32be(f, 6);
    fputc(0, f); fputc(n == 1 ? 0 : 1, f);
    fputc((n >> 8) & 255, f); fputc(n & 255, f);
    fputc(1, f); fputc(0xE0, f); /* 480 PPQN */
}
static void vlq(FILE *f, uint32_t v) {
    uint8_t data[4]; int n = 0;
    data[n++] = v & 127;
    while ((v >>= 7) && n < 4) data[n++] = (v & 127) | 128;
    while (n--) fputc(data[n], f);
}
static void simple_track(FILE *f, const char *name, unsigned ch,
                         unsigned delay_before, unsigned duration) {
    /* Track payload can be sized in advance: name event, on/off, EOT. */
    size_t name_len = strlen(name);
    assert(name_len < 60);
    char path[64];
    (void)path;
    unsigned first_size = delay_before > 127 ? delay_before > 16383 ? 3 : 2 : 1;
    unsigned duration_size = duration > 127 ? duration > 16383 ? 3 : 2 : 1;
    unsigned len = (unsigned)(4 + name_len + first_size + 3 + duration_size + 3 + 4);
    fwrite("MTrk", 1, 4, f); u32be(f, len);
    fputc(0, f); fputc(0xFF, f); fputc(3, f);
    fputc((int)name_len, f); fwrite(name, 1, name_len, f);
    vlq(f, delay_before); fputc(0x90 | (ch & 15), f); fputc(60 + ch, f); fputc(110, f);
    vlq(f, duration); fputc(0x80 | (ch & 15), f); fputc(60 + ch, f); fputc(0, f);
    fputc(0, f); fputc(0xFF, f); fputc(0x2F, f); fputc(0, f);
}
static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    long len = ftell(f);
    assert(len > 0);
    rewind(f);
    char *data = malloc((size_t)len + 1);
    assert(data && fread(data, 1, (size_t)len, f) == (size_t)len);
    data[len] = 0;
    fclose(f);
    return data;
}
static void two_tracks(void) {
    char midi[] = "/tmp/ppa-midi-core-XXXXXX";
    int fd = mkstemp(midi); assert(fd >= 0);
    FILE *f = fdopen(fd, "wb"); assert(f);
    start_song(f, 2);
    simple_track(f, "Lead", 0, 0, 480);
    simple_track(f, "Bass", 1, 480, 480);
    assert(fclose(f) == 0);

    PpaMidiTrack tracks[8]; int count = 0;
    char error[256] = "";
    assert(ppa_midi_open(midi, tracks, 8, &count, error, sizeof(error)));
    assert(count == 2);
    assert(tracks[0].notes == 1 && tracks[1].notes == 1);
    assert(tracks[0].enabled && tracks[1].enabled);
    tracks[0].wave = 2; /* triangle /\/\/\ */
    tracks[1].wave = 1; /* saw /|/| */
    char out[] = "/tmp/ppa-midi-core-asm-XXXXXX";
    fd = mkstemp(out); assert(fd >= 0); close(fd);
    int frames = 0, banks = 0;
    assert(ppa_midi_export(midi, tracks, count, true, out, 100000, 10,
                           &frames, &banks, error, sizeof(error)));
    assert(frames >= 2 && banks == 1);
    char *asmcode = read_all(out);
    assert(strstr(asmcode, "ST $0029,A"));
    assert(strstr(asmcode, "ST $0025,A"));
    assert(strstr(asmcode, ".bank 0001"));
    assert(strstr(asmcode, "ST $0022,A")); /* dynamic waveform */
    assert(strstr(asmcode, "ST $FF25,A"));
    assert(strstr(asmcode, "ST $FF26,A"));
    assert(strstr(asmcode, "ST $FF22,A"));
    assert(strstr(asmcode, "midi_wait_poll:"));
    assert(strstr(asmcode, "MOV BR-LO,D")); /* cached ROM bank */
    assert(strstr(asmcode, "midi_bank_next:"));
    assert(strstr(asmcode, ".byte $00,$00 ; song finished"));
    free(asmcode);
    unlink(out); unlink(midi);
}
static void long_song(void) {
    char midi[] = "/tmp/ppa-midi-long-XXXXXX";
    int fd = mkstemp(midi); assert(fd >= 0);
    FILE *f = fdopen(fd, "wb"); assert(f);
    start_song(f, 1);
    simple_track(f, "200 seconds", 0, 0, 480 * 400);
    assert(fclose(f) == 0);
    PpaMidiTrack tracks[8]; int count = 0;
    char error[256] = "";
    assert(ppa_midi_open(midi, tracks, 8, &count, error, sizeof(error)));
    char out[] = "/tmp/ppa-midi-long-asm-XXXXXX";
    fd = mkstemp(out); assert(fd >= 0); close(fd);
    int frames = 0, banks = 0;
    assert(ppa_midi_export(midi, tracks, count, false, out, 100000, 10,
                           &frames, &banks, error, sizeof(error)));
    assert(frames >= 1 && banks >= 1);
    unlink(out); unlink(midi);
}
static void run_tool(const char *exec, const char *input,
                     const char *output, const char *option) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        if (option) execl(exec, exec, input, output, option, (char *)NULL);
        else execl(exec, exec, input, output, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
/* Default ASM export is ~/PPA-Songs, so includes must resolve even
 * when the generated source is outside the repository examples folder. */
static void external_asm_includes(void) {
    char midi[]="/tmp/ppa-midi-external-XXXXXX";
    int fd=mkstemp(midi);assert(fd>=0);
    FILE *f=fdopen(fd,"wb");assert(f);
    start_song(f,1);
    simple_track(f,"External ASM",0,0,480);
    assert(fclose(f)==0);
    PpaMidiTrack tracks[8];int count=0;char error[256]="";
    assert(ppa_midi_open(midi,tracks,8,&count,error,sizeof(error)));
    char asm_file[]="/tmp/ppa-midi-external-asm-XXXXXX";
    fd=mkstemp(asm_file);assert(fd>=0);close(fd);
    int frames=0,banks=0;
    assert(ppa_midi_export(midi,tracks,count,false,asm_file,100000,10,
                           &frames,&banks,error,sizeof(error)));
    char prg[]="/tmp/ppa-midi-external-prg-XXXXXX";
    fd=mkstemp(prg);assert(fd>=0);close(fd);
    run_tool("./out/asm/ppa-1_asm",asm_file,prg,"--program");
    struct stat statbuf;
    assert(stat(prg,&statbuf)==0&&statbuf.st_size>=2*65536);
    unlink(prg);unlink(asm_file);unlink(midi);
}
static void multi_bank_song(void) {
    /* 10,000 alternating note events force >1 music bank. */
    char midi[] = "/tmp/ppa-midi-banked-XXXXXX";
    int fd = mkstemp(midi); assert(fd >= 0);
    FILE *f = fdopen(fd, "wb"); assert(f);
    start_song(f, 1);
    fwrite("MTrk", 1, 4, f);
    u32be(f, 5000u * 8u + 4u);
    for (unsigned i = 0; i < 5000; i++) {
        fputc(120, f); fputc(0x90, f); fputc(60, f); fputc(100, f);
        fputc(120, f); fputc(0x80, f); fputc(60, f); fputc(0, f);
    }
    fputc(0, f); fputc(0xFF, f); fputc(0x2F, f); fputc(0, f);
    assert(fclose(f) == 0);

    PpaMidiTrack tracks[8]; int count = 0;
    char error[256] = "";
    assert(ppa_midi_open(midi, tracks, 8, &count, error, sizeof(error)));
    const char *out = "examples/.test_native_bank.asm";
    int frames = 0, banks = 0;
    assert(ppa_midi_export(midi, tracks, count, false, out, 100000, 10,
                           &frames, &banks, error, sizeof(error)));
    assert(frames > 4681 && banks >= 2);
    char *asmcode = read_all(out);
    assert(strstr(asmcode, ".bank 0001"));
    assert(strstr(asmcode, ".bank 0002"));
    assert(strstr(asmcode, ".byte $FF,$FF ; next ROM bank"));
    free(asmcode);

    /* Compile the native C ASM and verify exact bank-aligned PRG/ROMPACK. */
    char prg[] = "/tmp/ppa-native-prg-XXXXXX";
    fd = mkstemp(prg); assert(fd >= 0); close(fd);
    char rom[] = "/tmp/ppa-native-rom-XXXXXX";
    fd = mkstemp(rom); assert(fd >= 0); close(fd);
    run_tool("./out/asm/ppa-1_asm", out, prg, "--program");
    struct stat stats;
    assert(stat(prg, &stats) == 0 && stats.st_size >= 3 * 65536);
    run_tool("./out/tools/ppa_rompack", prg, rom, NULL);
    assert(stat(rom, &stats) == 0 && stats.st_size == 2 * 1024 * 1024);

    unlink(prg); unlink(rom); unlink(out); unlink(midi);
}

/* A five-note chord within ONE MIDI track must spread across all four
 * oscillators. HIGH priority should select notes 76, 72, 67, 64,
 * leaving the lowest note 60 out until a voice becomes free. */
static void one_track_polyphony(void) {
    char midi[] = "/tmp/ppa-midi-poly-XXXXXX";
    int fd = mkstemp(midi); assert(fd >= 0);
    FILE *f = fdopen(fd, "wb"); assert(f);
    start_song(f, 1);
    fwrite("MTrk", 1, 4, f);
    u32be(f, 5u * 4u + (5u + 4u * 4u) + 4u);
    const unsigned notes[] = {60, 64, 67, 72, 76};
    for (unsigned i = 0; i < 5; ++i) {
        fputc(0, f); fputc(0x90, f); fputc(notes[i], f); fputc(100, f);
    }
    for (unsigned i = 0; i < 5; ++i) {
        if (i == 0) vlq(f, 480);
        else fputc(0, f);
        fputc(0x80, f); fputc(notes[i], f); fputc(0, f);
    }
    fputc(0, f); fputc(0xFF, f); fputc(0x2F, f); fputc(0, f);
    assert(fclose(f) == 0);
    PpaMidiTrack tracks[8]; int count = 0;
    char error[256] = "";
    assert(ppa_midi_open(midi, tracks, 8, &count, error, sizeof(error)));
    assert(count == 1 && tracks[0].notes == 5);
    PpaMidiPreview preview = {0};
    assert(ppa_midi_preview(midi, tracks, count, true, &preview,
                            error, sizeof(error)));
    assert(preview.peak_polyphony[0] == 5);
    assert(preview.max_simultaneous_notes == 5);
    int mapped = 0;
    for (int voice = 0; voice < 4; ++voice)
        if (preview.owner[voice][0] == 1) mapped++;
    assert(mapped == 4);
    tracks[0].wave = 2;
    tracks[0].poly = 1; /* high */
    PpaMidiPart parts[4]={
        {true,1,255,0,25,40,180,80},   /* highest: saw ADSR */
        {true,2,128,0,50,20,120,100},  /* second: triangle ADSR */
        {true,3,255,12,8,16,220,40},  /* third: sine + octave */
        {true,0,255,0,0,0,255,0}
    };
    PpaMidiPreview edited_preview={0};
    assert(ppa_midi_preview_parts(midi,tracks,count,parts,true,
                                   &edited_preview,error,sizeof(error)));
    assert(edited_preview.peak_polyphony[0] == 5);
    char out[] = "/tmp/ppa-midi-poly-asm-XXXXXX";
    fd = mkstemp(out); assert(fd >= 0); close(fd);
    int frames = 0, banks = 0;
    assert(ppa_midi_export_parts(midi, tracks, count, parts, true, out,
                                 100000, 10, &frames, &banks,
                                 error, sizeof(error)));
    char *asmcode = read_all(out);
    char *data = strstr(asmcode, ".bank 0001");
    assert(data != NULL);
    data = strstr(data, ".byte $");
    assert(data != NULL);
    unsigned char frame[39] = {0};
    unsigned k = 0;
    /* First compressed frame: duration, mask 0x0F, 4x9-byte voices. */
    char *cursor = data;
    while (k < sizeof(frame)) {
        char *line = strstr(cursor, ".byte ");
        assert(line != NULL);
        char *end = strchr(line, '\n');
        assert(end != NULL);
        for (char *p = line; p < end && k < sizeof(frame); ++p) {
            if (*p == '$') {
                unsigned value;
                assert(sscanf(p + 1, "%2x", &value) == 1);
                frame[k++] = (unsigned char)value;
            }
        }
        cursor = end + 1;
    }
    assert(frame[2] == 0x0F);
    const unsigned frequencies[] = {659, 523, 784, 330};
    for (unsigned i = 0; i < 4; ++i) {
        unsigned offset = 3 + i * 9;
        unsigned hz = frame[offset] | ((unsigned)frame[offset + 1] << 8);
        assert(hz == frequencies[i]);
        assert(frame[offset + 2] > 0);
        assert(frame[offset + 3] == (unsigned)parts[i].wave);
    }
    assert(frame[3+1*9+2] < frame[3+0*9+2]);

    /* Save and reload: MIDI payload, source tracks and per-lane waveforms. */
    char home[]="/tmp/ppa-ppasp-home-XXXXXX";
    assert(mkdtemp(home));
    const char *previous_home=getenv("HOME");
    char *copy_home=previous_home?strdup(previous_home):NULL;
    assert(setenv("HOME",home,1)==0);
    char saved[4096]={0};
    assert(ppa_project_save("polyphonic_test",midi,tracks,parts,count,true,
                            100000,10,saved,sizeof(saved),
                            error,sizeof(error)));
    assert(strstr(saved,"/PPA-Songs/polyphonic_test.ppasp"));
    char restored_midi[4096]={0};
    PpaMidiTrack restored[8]={0};
    PpaMidiPart restored_parts[8*4]={0};
    int restored_count=0,clock=0,tick=0;bool optim=false;
    assert(ppa_project_load(saved,restored_midi,sizeof(restored_midi),
                            restored,restored_parts,8,&restored_count,
                            &optim,&clock,&tick,error,sizeof(error)));
    assert(restored_count==1&&optim&&clock==100000&&tick==10);
    for(int i=0;i<4;i++) {
        assert(restored_parts[i].wave==parts[i].wave);
        assert(restored_parts[i].volume==parts[i].volume);
        assert(restored_parts[i].transpose==parts[i].transpose);
        assert(restored_parts[i].attack==parts[i].attack);
        assert(restored_parts[i].decay==parts[i].decay);
        assert(restored_parts[i].sustain==parts[i].sustain);
        assert(restored_parts[i].release==parts[i].release);
    }
    PpaMidiPreview reopened={0};
    assert(ppa_midi_preview_parts(restored_midi,restored,restored_count,
                                  restored_parts,true,&reopened,
                                  error,sizeof(error)));
    assert(reopened.peak_polyphony[0]==5);
    unlink(restored_midi);
    unlink(saved);
    char folder[4096];
    snprintf(folder,sizeof(folder),"%s/PPA-Songs",home);
    assert(rmdir(folder)==0);
    assert(rmdir(home)==0);
    if(copy_home){assert(setenv("HOME",copy_home,1)==0);free(copy_home);}
    else unsetenv("HOME");
    free(asmcode);
    unlink(out); unlink(midi);
}

/* Three equal, contiguous pitches must produce three independent GATE=2
 * writes (not just one long frame), including in the compressed stream.
 * A controller event inside the third note must not restart its envelope. */
static void repeated_notes(void) {
    char midi[] = "/tmp/ppa-midi-repeated-XXXXXX";
    int fd = mkstemp(midi); assert(fd >= 0);
    FILE *f = fdopen(fd, "wb"); assert(f);
    start_song(f, 1);
    const unsigned char events[] = {
        0, 0x90, 60, 100,
        0x83, 0x60, 0x80, 60, 0, 0, 0x90, 60, 100,
        0x83, 0x60, 0x80, 60, 0, 0, 0x90, 60, 100,
        0x81, 0x70, 0xB0, 7, 127,
        0x81, 0x70, 0x80, 60, 0,
        0, 0xFF, 0x2F, 0
    };
    fwrite("MTrk", 1, 4, f); u32be(f, sizeof(events));
    assert(fwrite(events, 1, sizeof(events), f) == sizeof(events));
    assert(fclose(f) == 0);

    PpaMidiTrack tracks[8]; int count = 0;
    char error[256] = "";
    assert(ppa_midi_open(midi, tracks, 8, &count, error, sizeof(error)));
    assert(count == 1 && tracks[0].notes == 3);
    tracks[0].sustain = 0; /* percussive sound: missing retriggers go silent */
    for (int optimize = 0; optimize <= 1; ++optimize) {
        char out[] = "/tmp/ppa-midi-repeated-asm-XXXXXX";
        fd = mkstemp(out); assert(fd >= 0); close(fd);
        int frames = 0, banks = 0;
        assert(ppa_midi_export(midi, tracks, count, optimize, out, 100000,
                               10, &frames, &banks, error, sizeof(error)));
        assert(banks == 1);
        char *asmcode = read_all(out);
        char *data = strstr(asmcode, ".bank 0001");
        assert(data);
        unsigned char bytes[256];
        size_t used = 0;
        for (char *line = strstr(data, ".byte "); line;
             line = strstr(line + 6, ".byte ")) {
            char *end = strchr(line, '\n');
            assert(end);
            for (char *p = line; p < end && *p != ';'; ++p) {
                if (*p != '$') continue;
                unsigned value;
                assert(sscanf(p + 1, "%2x", &value) == 1);
                assert(used < sizeof(bytes));
                bytes[used++] = (unsigned char)value;
            }
        }
        unsigned duration = 0, triggers = 0, releases = 0;
        size_t pos = 0;
        while (pos + 2 <= used) {
            unsigned ticks = ((unsigned)bytes[pos] << 8) | bytes[pos + 1];
            pos += 2;
            if (!ticks) break;
            assert(pos < used);
            unsigned mask = bytes[pos++];
            unsigned width = optimize ? 9 : 8;
            for (int voice = 0; voice < 4; ++voice) {
                if (!(mask & (1u << voice))) continue;
                assert(pos + width <= used);
                unsigned gate = bytes[pos + width - 1];
                if (gate == 2) {
                    assert(voice == 0);
                    assert(triggers < 3 && duration == triggers * 50);
                    ++triggers;
                } else if (voice == 0 && gate == 0) {
                    assert(duration == 150);
                    ++releases;
                }
                pos += width;
            }
            duration += ticks;
        }
        assert(triggers == 3 && releases == 1 && duration == 170);
        free(asmcode);
        unlink(out);
    }
    unlink(midi);
}

int main(void) {
    repeated_notes();
    two_tracks();
    one_track_polyphony();
    long_song();
    multi_bank_song();
    external_asm_includes();
    puts("PPA-1 MIDI native C parser and optimizer: OK");
    return 0;
}
