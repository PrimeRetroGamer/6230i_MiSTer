// SPDX-License-Identifier: GPL-3.0-or-later
// Compressed sound and video: the monitor passes the phone's stream to n6230idec (Linux) and plays what comes back. One
// page of control words and two rings in shared memory (PL_DEC_*). Counters only grow; a ring's index is the counter
// modulo its size. A new stream: the monitor clears its own words and changes gen; the decoder clears its words, then
// sets ack to gen. Until ack equals gen the monitor uses none of the decoder's words.
#ifndef N6230I_DEC_H
#define N6230I_DEC_H

#include <stdint.h>

// AAC has ADTS headers, M4A is AAC without any; PCM is 16-bit, the high byte first
enum { N6230IDEC_NONE, N6230IDEC_MP3, N6230IDEC_AAC, N6230IDEC_AMR, N6230IDEC_PCM, N6230IDEC_M4A };
#define N6230IDEC_AMR_CELL   32u     // AMR comes in cells: the frame with its type byte, then zeros
#define N6230IDEC_AMR_FRAMES 960u    // each gives 20 ms, also when it cannot be decoded
enum { N6230IVID_NONE, N6230IVID_H263, N6230IVID_MPEG4 };
#define N6230IVID_BLOCK      520u    // a block of a clip as the phone sends it (../mon/dsp.c)
#define N6230IVID_W_MAX      208u    // the phone's screen
#define N6230IVID_H_MAX      156u    // more would not fit a PL_DEC_VOUT_SLOT

struct n6230idec {
    // written by the monitor
    uint32_t gen;
    uint32_t codec;             // NONE: the stream has ended or was stopped
    uint32_t in_wr;             // bytes of the stream so far
    uint32_t in_end;            // 1: in_wr is all of it
    uint32_t pcm_rd;            // frames played
    uint32_t rate, channels;    // of PCM and M4A
    uint32_t pad[9];
    // written by the decoder
    uint32_t ack;
    uint32_t in_rd;             // bytes taken from the ring
    uint32_t used;              // bytes decoded: they gave the frames before pcm_wr
    uint32_t pcm_wr;            // frames made: 48 kHz, 16-bit stereo, left in the low half
    uint32_t done;              // 1: everything up to in_end is in the PCM ring
};

// A clip's picture stream, at N6230IVID_AT from PL_DEC_BASE. gen and ack work as above
#define N6230IVID_AT         0x100u
struct n6230ivid {
    // written by the monitor
    uint32_t gen;
    uint32_t codec;
    uint32_t in_wr;             // blocks put into PL_DEC_VIN
    uint32_t out_rd;            // pictures taken
    uint32_t contrast;          // 0-8, 4 as recorded
    uint32_t w, h;              // every picture is made this size; w is even
    uint32_t pad[9];
    // written by the decoder
    uint32_t ack;
    uint32_t in_rd;
    uint32_t out_wr;            // pictures made
    uint32_t done;              // 1: the clip's end has come, no more pictures
    struct { uint32_t number, w, h, pad; } pic[2];      // by output slot; number: the phone's, from the block
};

#endif
