"""Sanitized host tests of the actual MKV demuxer and MatroskaParser.

Codecs, GUI and the packet ring are stubbed; FileContext reads from an in-memory
image or disk file via a 4 KiB buffered reader matching STIO semantics.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
mkv_src = (ROOT / "src/SMS_ContainerMKV.c").read_text()
# Strip project headers that pull in PS2SDK headers; keep MatroskaParser.h and std headers.
mkv_body = re.sub(
    r'^#include "(?!MatroskaParser\.h)[^"]+"\s*$',
    '',
    mkv_src,
    flags=re.M,
)

harness_prefix = r"""
#define _FILE_OFFSET_BITS 64
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t u64;
#define SMS_MAX_STREAMS 8
#define SMS_NOPTS_VALUE INT64_MIN
#define SMS_TIME_BASE 1000
#define SMS_MKTAG(a,b,c,d) ((uint32_t)(a)|((uint32_t)(b)<<8)|((uint32_t)(c)<<16)|((uint32_t)(d)<<24))
#define SMS_CONT_FLAGS_SEEKABLE 0x00000001
#define SMS_STRM_FLAGS_AUDIO 0x00000001
#define SMS_STRM_FLAGS_VIDEO 0x00000002
#define SMS_STRM_FLAGS_SUBTL 0x00000004
#define SMS_PKT_FLAG_KEY 0x00000001
#define SMS_PKT_FLAG_SUB 0x00000002

typedef enum SMS_CodecType {
 SMS_CodecTypeUnknown = -1, SMS_CodecTypeVideo, SMS_CodecTypeAudio
} SMS_CodecType;

typedef enum SMS_CodecID {
 SMS_CodecID_NULL,   SMS_CodecID_MPEG4,   SMS_CodecID_MSMPEG4V3,
 SMS_CodecID_MPEG1,  SMS_CodecID_MPEG2,
 SMS_CodecID_MP2,    SMS_CodecID_MP3,     SMS_CodecID_AC3,
 SMS_CodecID_DTS,    SMS_CodecID_OGGV,    SMS_CodecID_WMA_V1,
 SMS_CodecID_WMA_V2, SMS_CodecID_PCM16LE, SMS_CodecID_PCM16BE,
 SMS_CodecID_AAC,    SMS_CodecID_FLAC,    SMS_CodecID_DXSB,
 SMS_CodecID_SUBRIP
} SMS_CodecID;

typedef struct SMS_CodecTag { SMS_CodecID m_ID; uint32_t m_Tag; } SMS_CodecTag;
typedef struct SMS_Rational { int m_Num; int m_Den; } SMS_Rational;
typedef struct SMS_AudioInfo { int m_SampleRate; int m_nChannels; int m_BitRate; } SMS_AudioInfo;
typedef struct FLACData {
 SMS_AudioInfo m_Info; int m_MinBlockSz; int m_MaxBlockSz;
 int m_MinFrameSz; int m_MaxFrameSz; int m_BPS; unsigned int m_Duration;
} FLACData;

typedef struct SMS_BitContext {
 const uint8_t *m_pBuf;
 int m_Idx;
 int m_Size;
} SMS_BitContext;

static void SMS_InitGetBits(SMS_BitContext *ctx, const void *buf, int nbits) {
 ctx->m_pBuf = (const uint8_t *)buf;
 ctx->m_Idx = 0;
 ctx->m_Size = nbits;
}
static unsigned int SMS_GetBits(SMS_BitContext *ctx, int n) {
 unsigned int v = 0;
 for (int i = 0; i < n; ++i) {
  int byte_idx = ctx->m_Idx >> 3;
  int bit_idx = 7 - (ctx->m_Idx & 7);
  v = (v << 1) | ((ctx->m_pBuf[byte_idx] >> bit_idx) & 1U);
  ++ctx->m_Idx;
 }
 return v;
}

static unsigned int SMS_GetFourCC(const char *apID) {
 return (unsigned char)apID[0] + ((unsigned char)apID[1] << 8) +
        ((unsigned char)apID[2] << 16) + ((unsigned char)apID[3] << 24);
}

typedef struct SMS_CodecContext {
 uint32_t m_FrameRate, m_FrameRateBase, m_FrameSize;
 int32_t m_Width, m_Height, m_SampleRate, m_BitRate;
 SMS_CodecType m_Type;
 SMS_CodecID m_ID;
 uint32_t m_Tag, m_Flags;
 void *m_pIntBuf, *m_pCodec, *m_pUserData;
 short m_UserDataLen, m_Channels, m_BitsPerSample, m_BlockAlign;
} SMS_CodecContext;

typedef struct SMS_AVPacket {
 int64_t m_PTS, m_DTS;
 uint8_t *m_pData;
 uint32_t m_Size, m_AllocSize, m_StmIdx, m_Flags;
 int32_t m_Duration;
} SMS_AVPacket;

typedef struct SMS_RingBuffer { int m_Capacity; } SMS_RingBuffer;

typedef struct SMS_Stream {
 SMS_Rational m_TimeBase;
 int64_t m_CurDTS, m_Duration;
 int32_t m_SampleRate;
 uint32_t m_RealFrameRate, m_RealFrameRateBase, m_Flags;
 SMS_CodecContext *m_pCodec;
 char *m_pName;
 uint32_t m_ID;
 void *m_pCtx;
 SMS_RingBuffer *m_pPktBuf;
 void (*Destroy)(struct SMS_Stream *);
} SMS_Stream;

typedef struct FileContext FileContext;
struct FileContext {
 unsigned int m_Size, m_CurPos;
 char *m_pPath;
 void *m_pData;
 int (*Read)(FileContext *, void *, unsigned int);
 int (*Seek)(FileContext *, unsigned int);
 void (*Destroy)(FileContext *);
};

typedef struct SMS_Container SMS_Container;
struct SMS_Container {
 SMS_Stream *m_pStm[SMS_MAX_STREAMS];
 int64_t m_Duration, m_StartTime;
 uint32_t m_nStm, m_Flags;
 FileContext *m_pFileCtx;
 char *m_pName;
 void *m_pCtx;
 void *m_pPlayList, *m_pPlayItem;
 int m_DefPackSize, m_DefPackIdx;
 SMS_AVPacket *(*AllocPacket)(SMS_RingBuffer *, int);
 int (*ReadPacket)(SMS_Container *, int *);
 void (*Destroy)(SMS_Container *, int);
 int (*Seek)(SMS_Container *, int, int, uint32_t);
};

static char g_pMKV[] = "MKV";
static unsigned char s_FakeSynthBuf[64];
static unsigned char s_FakeAudSPR[64];
#define SMS_SYNTH_BUFFER s_FakeSynthBuf
#define SMS_AUD_SPR s_FakeAudSPR
static void *g_pSynthBuffer;

static int toupper_ascii(int c) { return (c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c; }

static SMS_CodecID SMS_CodecGetID(SMS_CodecType aType, uint32_t aTag) {
 static const SMS_CodecTag vtags[] = {
  { SMS_CodecID_MPEG4, SMS_MKTAG('D','I','V','X') },
  { SMS_CodecID_MPEG4, SMS_MKTAG('D','X','5','0') },
  { SMS_CodecID_MPEG4, SMS_MKTAG('X','V','I','D') },
  { SMS_CodecID_MPEG4, SMS_MKTAG('m','p','4','v') },
  { SMS_CodecID_MSMPEG4V3, SMS_MKTAG('D','I','V','3') },
  { SMS_CodecID_NULL, 0 }
 };
 static const SMS_CodecTag atags[] = {
  { SMS_CodecID_MP2, 0x0050 },
  { SMS_CodecID_MP3, 0x0055 },
  { SMS_CodecID_AC3, 0x2000 },
  { SMS_CodecID_DTS, 0x2001 },
  { SMS_CodecID_WMA_V1, 0x0160 },
  { SMS_CodecID_WMA_V2, 0x0161 },
  { SMS_CodecID_PCM16LE, 0x0001 },
  { SMS_CodecID_NULL, 0 }
 };
 const SMS_CodecTag *t = aType == SMS_CodecTypeVideo ? vtags : atags;
 while (t->m_ID != SMS_CodecID_NULL) {
  if (toupper_ascii((aTag >> 0) & 0xFF) == toupper_ascii((t->m_Tag >> 0) & 0xFF) &&
      toupper_ascii((aTag >> 8) & 0xFF) == toupper_ascii((t->m_Tag >> 8) & 0xFF) &&
      toupper_ascii((aTag >> 16) & 0xFF) == toupper_ascii((t->m_Tag >> 16) & 0xFF) &&
      toupper_ascii((aTag >> 24) & 0xFF) == toupper_ascii((t->m_Tag >> 24) & 0xFF))
   return t->m_ID;
  ++t;
 }
 return SMS_CodecID_NULL;
}

static void SMSContainer_SetPTSInfo(SMS_Stream *s, int num, int den) {
 s->m_TimeBase.m_Num = num;
 s->m_TimeBase.m_Den = den;
}

static int SMSContainer_SetName(SMS_Container *c, FileContext *f) {
 (void)f;
 c->m_Duration = 0;
 return 1;
}

static void SMS_DestroyContainer(SMS_Container *c, int afAll) {
 for (uint32_t i = 0; i < c->m_nStm; ++i) {
  SMS_Stream *s = c->m_pStm[i];
  if (!s) continue;
  c->m_pStm[i] = NULL;
  if (s->Destroy) s->Destroy(s);
  if (s->m_pCodec) {
   free(s->m_pCodec->m_pUserData);
   free(s->m_pCodec);
  }
  free(s->m_pName);
  free(s);
 }
 c->m_nStm = 0;
 free(c->m_pCtx);
 c->m_pCtx = NULL;
 if (afAll) {
  if (c->m_pFileCtx && c->m_pFileCtx->Destroy)
   c->m_pFileCtx->Destroy(c->m_pFileCtx);
  free(c);
 }
}
"""

harness_tests = r"""
static SMS_AVPacket *g_LastPkt;

static SMS_AVPacket *test_alloc_pkt(SMS_RingBuffer *rb, int size) {
 int cap = rb ? rb->m_Capacity : 0;
 int alloc_sz = (size + 64 + 63) & ~63;
 if (alloc_sz > cap) return NULL;
 free(g_LastPkt);
 g_LastPkt = (SMS_AVPacket *)malloc((size_t)alloc_sz);
 assert(g_LastPkt);
 memset(g_LastPkt, 0xAA, (size_t)alloc_sz); /* fill with non-zero to verify tail zero-padding */
 g_LastPkt->m_PTS = SMS_NOPTS_VALUE;
 g_LastPkt->m_DTS = SMS_NOPTS_VALUE;
 g_LastPkt->m_StmIdx = 0;
 g_LastPkt->m_Flags = 0;
 g_LastPkt->m_Duration = 0;
 g_LastPkt->m_pData = ((uint8_t *)g_LastPkt) + 64;
 g_LastPkt->m_Size = (uint32_t)size;
 return g_LastPkt;
}

typedef struct { FILE *fp; } DiskFile;
static int disk_read(FileContext *f, void *buf, unsigned int sz) {
 DiskFile *df = (DiskFile *)f->m_pData;
 size_t n = fread(buf, 1, sz, df->fp);
 f->m_CurPos += (unsigned int)n;
 return (int)n;
}
static int disk_seek(FileContext *f, unsigned int pos) {
 DiskFile *df = (DiskFile *)f->m_pData;
 if (pos > f->m_Size) return -1;
 if (fseeko(df->fp, (off_t)pos, SEEK_SET) != 0) return -1;
 f->m_CurPos = pos;
 return (int)pos;
}
static void disk_destroy(FileContext *f) {
 DiskFile *df = (DiskFile *)f->m_pData;
 if (df && df->fp) fclose(df->fp);
 free(df);
 free(f->m_pPath);
 free(f);
}

static FileContext *open_disk(const char *path) {
 FILE *fp = fopen(path, "rb");
 assert(fp);
 fseeko(fp, 0, SEEK_END);
 off_t sz = ftello(fp);
 fseeko(fp, 0, SEEK_SET);
 FileContext *f = (FileContext *)calloc(1, sizeof(*f));
 DiskFile *df = (DiskFile *)calloc(1, sizeof(*df));
 df->fp = fp;
 f->m_Size = (unsigned int)sz;
 f->m_CurPos = 0;
 f->m_pPath = strdup(path);
 f->m_pData = df;
 f->Read = disk_read;
 f->Seek = disk_seek;
 f->Destroy = disk_destroy;
 return f;
}

static SMS_Container *open_mkv(const char *path, int expect_ok) {
 FileContext *f = open_disk(path);
 SMS_Container *c = (SMS_Container *)calloc(1, sizeof(*c));
 c->m_pFileCtx = f;
 c->AllocPacket = test_alloc_pkt;
 int ok = SMS_GetContainerMKV(c);
 assert(ok == expect_ok);
 if (!ok) {
  SMS_DestroyContainer(c, 1);
  return NULL;
 }
 assert(c->m_pName == g_pMKV);
 return c;
}

static SMS_RingBuffer g_VidRB = { 2 * 1024 * 1024 };
static SMS_RingBuffer g_AudRB = { 512 * 1024 };
static SMS_RingBuffer g_SubRB = { 16384 };

static void attach_rings(SMS_Container *c, int disable_subs) {
 for (uint32_t i = 0; i < c->m_nStm; ++i) {
  SMS_Stream *s = c->m_pStm[i];
  if (s->m_Flags & SMS_STRM_FLAGS_VIDEO) s->m_pPktBuf = &g_VidRB;
  else if (s->m_Flags & SMS_STRM_FLAGS_AUDIO) s->m_pPktBuf = &g_AudRB;
  else if ((s->m_Flags & SMS_STRM_FLAGS_SUBTL) && !disable_subs) s->m_pPktBuf = &g_SubRB;
  else s->m_pPktBuf = NULL;
 }
}

static void check_tail_zero_pad(const SMS_AVPacket *p) {
 uint32_t pad = ((p->m_Size + 15U) & ~15U) - p->m_Size;
 for (uint32_t i = 0; i < pad; ++i)
  assert(p->m_pData[p->m_Size + i] == 0);
}

static void test_sample_mkv(const char *path) {
 SMS_Container *c = open_mkv(path, 1);
 assert(c->m_nStm == 3);
 assert(c->m_pStm[0]->m_pCodec->m_ID == SMS_CodecID_MPEG2);
 assert(c->m_pStm[0]->m_pCodec->m_Width == 720);
 assert(c->m_pStm[0]->m_pCodec->m_Height == 480);
 assert(c->m_pStm[0]->m_pCodec->m_FrameRate == 30000);
 assert(c->m_pStm[0]->m_pCodec->m_FrameRateBase == 1001);
 assert(c->m_pStm[1]->m_pCodec->m_ID == SMS_CodecID_AC3);
 assert(c->m_pStm[1]->m_pCodec->m_Channels == 6);
 assert(c->m_pStm[1]->m_pCodec->m_SampleRate == 48000);
 assert(strcmp(c->m_pStm[1]->m_pName, "eng - Surround 5.1") == 0);
 assert(c->m_pStm[2]->m_pCodec->m_ID == SMS_CodecID_AC3);
 assert(c->m_pStm[2]->m_pCodec->m_Channels == 2);
 assert(strcmp(c->m_pStm[2]->m_pName, "jpn - Stereo") == 0);
 assert(c->m_Flags & SMS_CONT_FLAGS_SEEKABLE);
 assert(c->m_Duration > 1490000 && c->m_Duration < 1500000);
 assert(g_pSynthBuffer == SMS_SYNTH_BUFFER);

 attach_rings(c, 0);
 int seen[3] = {0,0,0};
 for (int i = 0; i < 20; ++i) {
  int idx = -1;
  int sz = c->ReadPacket(c, &idx);
  assert(sz > 0 && idx >= 0 && idx < 3);
  seen[idx]++;
  assert(g_LastPkt->m_StmIdx == (uint32_t)idx);
  check_tail_zero_pad(g_LastPkt);
  if (i == 0 && idx == 0) {
   assert(g_LastPkt->m_Flags & SMS_PKT_FLAG_KEY);
   assert(g_LastPkt->m_pData[0] == 0x00 && g_LastPkt->m_pData[1] == 0x00 &&
          g_LastPkt->m_pData[2] == 0x01 && g_LastPkt->m_pData[3] == 0xB3);
  }
 }
 assert(seen[0] > 0 && seen[1] > 0 && seen[2] > 0);

 /* Backward seek to 300s */
 assert(c->Seek(c, 0, -1, 300000) == 1);
 int idx = -1;
 assert(c->ReadPacket(c, &idx) > 0);
 assert(g_LastPkt->m_PTS >= 299000 && g_LastPkt->m_PTS <= 300500);

 /* Forward seek to 600s */
 assert(c->Seek(c, 0, 1, 600000) == 1);
 assert(c->ReadPacket(c, &idx) > 0);
 assert(g_LastPkt->m_PTS >= 600000 && g_LastPkt->m_PTS < 610000);

 /* Forward seek past end returns 0 */
 assert(c->Seek(c, 0, 1, (uint32_t)c->m_Duration + 1000) == 0);
 assert(c->Seek(c, 0, 1, (uint32_t)c->m_Duration - 10) == 0);

 /* Backward seek to 0 */
 assert(c->Seek(c, 0, -1, 0) == 1);
 assert(c->ReadPacket(c, &idx) > 0);
 assert(g_LastPkt->m_PTS == 0);

 c->Destroy(c, 1);
 free(g_LastPkt); g_LastPkt = NULL;
 printf("PASS sample.mkv\n");
}

static void test_mpeg4_subs(const char *path, int disable_subs) {
 SMS_Container *c = open_mkv(path, 1);
 assert(c->m_nStm == 4);
 assert(c->m_pStm[0]->m_pCodec->m_ID == SMS_CodecID_MPEG4);
 assert(c->m_pStm[1]->m_pCodec->m_ID == SMS_CodecID_MP2);
 assert(c->m_pStm[2]->m_pCodec->m_ID == SMS_CodecID_SUBRIP);
 assert(c->m_pStm[3]->m_pCodec->m_ID == SMS_CodecID_SUBRIP);
 assert(g_pSynthBuffer == SMS_AUD_SPR);
 assert(c->m_Flags & SMS_CONT_FLAGS_SEEKABLE);

 attach_rings(c, disable_subs);
 int counts[4] = {0,0,0,0};
 int idx = -1;
 while (c->ReadPacket(c, &idx) > 0) {
  assert(idx >= 0 && idx < 4);
  counts[idx]++;
  if (idx >= 2) {
   assert(!disable_subs);
   assert(g_LastPkt->m_Flags & SMS_PKT_FLAG_SUB);
   assert(g_LastPkt->m_Duration > 0);
  } else {
   check_tail_zero_pad(g_LastPkt);
  }
 }
 assert(counts[0] > 0 && counts[1] > 0);
 if (disable_subs) assert(counts[2] == 0 && counts[3] == 0);
 else assert(counts[2] > 0 && counts[3] > 0);

 c->Destroy(c, 1);
 free(g_LastPkt); g_LastPkt = NULL;
 printf("PASS mpeg4_subs(disable=%d)\n", disable_subs);
}

static void test_audio_codecs(const char *path, int expected_id, int expected_ch, int check_userdata) {
 SMS_Container *c = open_mkv(path, 1);
 assert(c->m_nStm == 1);
 assert((int)c->m_pStm[0]->m_pCodec->m_ID == expected_id);
 assert(c->m_pStm[0]->m_pCodec->m_Channels == expected_ch);
 assert(!(c->m_Flags & SMS_CONT_FLAGS_SEEKABLE));
 if (check_userdata) assert(c->m_pStm[0]->m_pCodec->m_pUserData != NULL && c->m_pStm[0]->m_pCodec->m_UserDataLen > 0);

 attach_rings(c, 0);
 int idx = -1, n = 0;
 while (c->ReadPacket(c, &idx) > 0) {
  assert(idx == 0);
  assert(g_LastPkt->m_Flags & SMS_PKT_FLAG_KEY);
  ++n;
 }
 assert(n > 0);
 c->Destroy(c, 1);
 free(g_LastPkt); g_LastPkt = NULL;
 printf("PASS audio_codec(%d)\n", expected_id);
}

static void test_crafted_vfw_acm_prepend(const char *path) {
 SMS_Container *c = open_mkv(path, 1);
 assert(c->m_nStm == 3);
 assert(c->m_pStm[0]->m_pCodec->m_ID == SMS_CodecID_MPEG4);
 assert(c->m_pStm[0]->m_pCodec->m_Width == 320);
 assert(c->m_pStm[0]->m_pCodec->m_Height == 240);
 assert(c->m_pStm[1]->m_pCodec->m_ID == SMS_CodecID_WMA_V2);
 assert(c->m_pStm[1]->m_pCodec->m_UserDataLen == 6);
 assert(c->m_pStm[2]->m_pCodec->m_ID == SMS_CodecID_SUBRIP);

 attach_rings(c, 0);
 int idx = -1;
 int sz0 = c->ReadPacket(c, &idx);
 assert(sz0 == 5 && idx == 0);
 assert(memcmp(g_LastPkt->m_pData, "\x00\x00\x01\xb0\x01", 5) == 0);
 int sz1 = c->ReadPacket(c, &idx);
 assert(sz1 == 4 && idx == 1);
 assert(memcmp(g_LastPkt->m_pData, "\x0b\x77\x11\x22", 4) == 0);
 int sz2 = c->ReadPacket(c, &idx);
 assert(sz2 == 5 && idx == 2);
 assert(memcmp(g_LastPkt->m_pData, "Hello", 5) == 0);
 assert(c->ReadPacket(c, &idx) < 0);

 c->Destroy(c, 1);
 free(g_LastPkt); g_LastPkt = NULL;
 printf("PASS crafted_vfw_acm_prepend\n");
}

static void test_crafted_mpeg2_seqhdr(const char *path) {
 SMS_Container *c = open_mkv(path, 1);
 assert(c->m_nStm == 2);
 assert(c->m_pStm[0]->m_pCodec->m_ID == SMS_CodecID_MPEG2);
 assert(c->m_pStm[1]->m_pCodec->m_ID == SMS_CodecID_SUBRIP);
 assert(c->m_pStm[0]->m_pCodec->m_UserDataLen == 4);
 attach_rings(c, 0);
 int idx = -1;
 int sz = c->ReadPacket(c, &idx);
 assert(idx == 0 && sz == 8);
 assert(memcmp(g_LastPkt->m_pData, "\x00\x00\x01\xb3\x00\x00\x01\x00", 8) == 0);
 /* Second frame should NOT re-prepend sequence header */
 sz = c->ReadPacket(c, &idx);
 assert(idx == 0 && sz == 4);
 assert(memcmp(g_LastPkt->m_pData, "\x00\x00\x01\x00", 4) == 0);
 /* After Seek, m_NeedSeqHdr is re-armed */
 assert(c->Seek(c, 0, -1, 0) == 1);
 sz = c->ReadPacket(c, &idx);
 assert(idx == 0 && sz == 8);
 assert(memcmp(g_LastPkt->m_pData, "\x00\x00\x01\xb3\x00\x00\x01\x00", 8) == 0);
 c->Destroy(c, 1);
 free(g_LastPkt); g_LastPkt = NULL;
 printf("PASS crafted_mpeg2_seqhdr\n");
}

static void test_video_id(const char *path, int expected_vid, void *expected_synth) {
 SMS_Container *c = open_mkv(path, 1);
 assert(c->m_nStm >= 1);
 assert((int)c->m_pStm[0]->m_pCodec->m_ID == expected_vid);
 assert(g_pSynthBuffer == expected_synth);
 attach_rings(c, 0);
 int idx = -1;
 assert(c->ReadPacket(c, &idx) > 0);
 c->Destroy(c, 1);
 free(g_LastPkt); g_LastPkt = NULL;
 printf("PASS video_id(%d)\n", expected_vid);
}

static void test_rejected(const char *path) {
 SMS_Container *c = open_mkv(path, 0);
 assert(c == NULL);
 free(g_LastPkt); g_LastPkt = NULL;
 printf("PASS reject(%s)\n", path);
}

int main(int argc, char **argv) {
 assert(argc >= 3);
 const char *mode = argv[1];
 if (!strcmp(mode, "sample")) test_sample_mkv(argv[2]);
 else if (!strcmp(mode, "mpeg4subs")) test_mpeg4_subs(argv[2], 0);
 else if (!strcmp(mode, "mpeg4nosubs")) test_mpeg4_subs(argv[2], 1);
 else if (!strcmp(mode, "audio")) {
  assert(argc == 6);
  test_audio_codecs(argv[2], atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
 } else if (!strcmp(mode, "crafted")) test_crafted_vfw_acm_prepend(argv[2]);
 else if (!strcmp(mode, "seqhdr")) test_crafted_mpeg2_seqhdr(argv[2]);
 else if (!strcmp(mode, "vid")) {
  assert(argc == 5);
  test_video_id(argv[2], atoi(argv[3]), atoi(argv[4]) ? (void *)SMS_SYNTH_BUFFER : (void *)SMS_AUD_SPR);
 } else if (!strcmp(mode, "reject")) test_rejected(argv[2]);
 else assert(0);
 return 0;
}
"""


def ebml_id(val: int) -> bytes:
    if val < 0x100:
        return bytes([val])
    if val < 0x10000:
        return struct.pack(">H", val)
    if val < 0x1000000:
        return struct.pack(">I", val)[1:]
    return struct.pack(">I", val)


def ebml_vint(n: int) -> bytes:
    if n < 0x7F:
        return bytes([0x80 | n])
    if n < 0x3FFF:
        return struct.pack(">H", 0x4000 | n)
    if n < 0x1FFFFF:
        return struct.pack(">I", 0x200000 | n)[1:]
    return struct.pack(">I", 0x10000000 | n)


def elem(eid: int, payload: bytes) -> bytes:
    return ebml_id(eid) + ebml_vint(len(payload)) + payload


def uint_elem(eid: int, val: int, size: int = 1) -> bytes:
    return elem(eid, val.to_bytes(size, "big"))


def build_crafted_mkv() -> bytes:
    # EBML header
    ebml = elem(
        0x1A45DFA3,
        uint_elem(0x4286, 1)
        + uint_elem(0x42F7, 1)
        + uint_elem(0x42F2, 4)
        + uint_elem(0x42F3, 8)
        + elem(0x4282, b"matroska")
        + uint_elem(0x4287, 2)
        + uint_elem(0x4285, 2),
    )
    info = elem(
        0x1549A966,
        uint_elem(0x2AD7B1, 1000000, 3) + elem(0x4489, struct.pack(">d", 1000.0)),
    )
    # Track 1: V_MS/VFW/FOURCC (XVID) with COMP_PREPEND 00 00 01
    bih = struct.pack("<IIIHH4sIIIII", 40, 320, 240, 1, 24, b"XVID", 0, 0, 0, 0, 0)
    comp_v = elem(
        0x6D80,
        elem(
            0x6240,
            elem(0x5034, uint_elem(0x4254, 3) + elem(0x4255, b"\x00\x00\x01")),
        ),
    )
    trk1 = elem(
        0xAE,
        uint_elem(0xD7, 1)
        + uint_elem(0x83, 1)
        + elem(0x86, b"V_MS/VFW/FOURCC")
        + elem(0x63A2, bih)
        + elem(0xE0, uint_elem(0xB0, 320, 2) + uint_elem(0xBA, 240, 2))
        + comp_v,
    )
    # Track 2: A_MS/ACM (WMA v2 = 0x0161) with 6 extra bytes + COMP_PREPEND 0b 77
    wfx = struct.pack("<HHIIHHH6s", 0x0161, 2, 44100, 16000, 768, 16, 6, b"\x01\x02\x03\x04\x05\x06")
    comp_a = elem(
        0x6D80,
        elem(
            0x6240,
            elem(0x5034, uint_elem(0x4254, 3) + elem(0x4255, b"\x0b\x77")),
        ),
    )
    trk2 = elem(
        0xAE,
        uint_elem(0xD7, 2)
        + uint_elem(0x83, 2)
        + elem(0x86, b"A_MS/ACM")
        + elem(0xE1, elem(0xB5, struct.pack(">f", 44100.0)) + uint_elem(0x9F, 2))
        + elem(0x63A2, wfx)
        + comp_a,
    )
    # Track 3: S_TEXT/UTF8
    trk3 = elem(
        0xAE,
        uint_elem(0xD7, 3)
        + uint_elem(0x83, 17)
        + elem(0x86, b"S_TEXT/UTF8"),
    )
    # Track 4: unsupported H.264 video (must be masked and ignored)
    trk4 = elem(
        0xAE,
        uint_elem(0xD7, 4)
        + uint_elem(0x83, 1)
        + elem(0x86, b"V_MPEG4/ISO/AVC")
        + elem(0xE0, uint_elem(0xB0, 640, 2) + uint_elem(0xBA, 480, 2)),
    )
    tracks = elem(0x1654AE6B, trk1 + trk2 + trk3 + trk4)

    # SimpleBlock / BlockGroup
    blk_v = elem(0xA3, b"\x81\x00\x00\x80" + b"\xb0\x01")
    blk_a = elem(0xA3, b"\x82\x00\x0a\x80" + b"\x11\x22")
    blk_s = elem(0xA0, elem(0xA1, b"\x83\x00\x14\x00Hello") + uint_elem(0x9B, 500, 2))
    blk_bad = elem(0xA3, b"\x84\x00\x00\x80" + b"\xde\xad\xbe\xef")
    cluster = elem(0x1F43B675, uint_elem(0xE7, 0) + blk_v + blk_a + blk_s + blk_bad)

    segment = elem(0x18538067, info + tracks + cluster)
    return ebml + segment


def build_crafted_mpeg2_seqhdr_mkv() -> bytes:
    ebml = elem(
        0x1A45DFA3,
        uint_elem(0x4286, 1)
        + uint_elem(0x42F7, 1)
        + uint_elem(0x42F2, 4)
        + uint_elem(0x42F3, 8)
        + elem(0x4282, b"matroska")
        + uint_elem(0x4287, 2)
        + uint_elem(0x4285, 2),
    )
    info = elem(
        0x1549A966,
        uint_elem(0x2AD7B1, 1000000, 3) + elem(0x4489, struct.pack(">d", 1000.0)),
    )
    trk1 = elem(
        0xAE,
        uint_elem(0xD7, 1)
        + uint_elem(0x83, 1)
        + elem(0x86, b"V_MPEG2")
        + elem(0x63A2, b"\x00\x00\x01\xb3")
        + elem(0xE0, uint_elem(0xB0, 720, 2) + uint_elem(0xBA, 480, 2)),
    )
    # ASS track (unsupported -> skipped) and SRT track (kept)
    trk2 = elem(0xAE, uint_elem(0xD7, 2) + uint_elem(0x83, 17) + elem(0x86, b"S_TEXT/ASS"))
    trk3 = elem(0xAE, uint_elem(0xD7, 3) + uint_elem(0x83, 17) + elem(0x86, b"S_TEXT/UTF8"))
    tracks = elem(0x1654AE6B, trk1 + trk2 + trk3)
    blk1 = elem(0xA3, b"\x81\x00\x00\x80" + b"\x00\x00\x01\x00")
    blk2 = elem(0xA3, b"\x81\x00\x21\x00" + b"\x00\x00\x01\x00")
    cluster = elem(0x1F43B675, uint_elem(0xE7, 0) + blk1 + blk2)
    return ebml + elem(0x18538067, info + tracks + cluster)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.parse_args()

    c_src = harness_prefix + "\n" + mkv_body + "\n" + harness_tests
    with tempfile.TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        src_path = tmp / "test_mkv.c"
        exe_path = tmp / "test_mkv"
        src_path.write_text(c_src)

        cc = os.environ.get("CC", "cc")
        mp_obj = tmp / "MatroskaParser.o"
        subprocess.run(
            [
                cc, "-g", "-O1", "-std=gnu99", "-w",
                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                "-I", str(ROOT / "include"),
                "-c", str(ROOT / "src/MatroskaParser.c"),
                "-o", str(mp_obj),
            ],
            check=True,
        )
        subprocess.run(
            [
                cc, "-g", "-O1", "-std=gnu99", "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-function", "-Wno-pointer-to-int-cast",
                "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                "-I", str(ROOT / "include"),
                str(src_path),
                str(mp_obj),
                "-lm", "-o", str(exe_path),
            ],
            check=True,
        )

        sample = ROOT / "sample.mkv"
        if sample.exists():
            subprocess.run([str(exe_path), "sample", str(sample)], check=True)

        crafted = tmp / "crafted.mkv"
        crafted.write_bytes(build_crafted_mkv())
        subprocess.run([str(exe_path), "crafted", str(crafted)], check=True)

        seqhdr = tmp / "seqhdr.mkv"
        seqhdr.write_bytes(build_crafted_mpeg2_seqhdr_mkv())
        subprocess.run([str(exe_path), "seqhdr", str(seqhdr)], check=True)

        not_mkv = tmp / "bad.mkv"
        not_mkv.write_bytes(b"RIFF\x00\x00\x00\x00AVI LIST")
        subprocess.run([str(exe_path), "reject", str(not_mkv)], check=True)

        trunc = tmp / "trunc.mkv"
        trunc.write_bytes(b"\x1a\x45\xdf\xa3\x9f\x42\x86\x81\x01")
        subprocess.run([str(exe_path), "reject", str(trunc)], check=True)

        ffmpeg = shutil.which("ffmpeg")
        if ffmpeg:
            srt1 = tmp / "sub1.srt"
            srt2 = tmp / "sub2.srt"
            srt1.write_text("1\n00:00:00,100 --> 00:00:00,900\nFirst line\n\n2\n00:00:01,000 --> 00:00:01,800\n   \n\n")
            srt2.write_text("1\n00:00:00,200 --> 00:00:01,200\nSegunda\n\n")

            mp4_subs = tmp / "mpeg4_subs.mkv"
            subprocess.run(
                [
                    ffmpeg, "-y", "-v", "error",
                    "-f", "lavfi", "-i", "testsrc=size=160x120:rate=25:duration=2",
                    "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=2",
                    "-i", str(srt1), "-i", str(srt2),
                    "-map", "0:v", "-map", "1:a", "-map", "2:s", "-map", "3:s",
                    "-c:v", "mpeg4", "-c:a", "mp2", "-c:s", "srt",
                    "-metadata:s:s:0", "language=eng", "-metadata:s:s:1", "language=spa",
                    str(mp4_subs),
                ],
                check=True,
            )
            subprocess.run([str(exe_path), "mpeg4subs", str(mp4_subs)], check=True)
            subprocess.run([str(exe_path), "mpeg4nosubs", str(mp4_subs)], check=True)

            # Audio codecs: AAC (14), Vorbis (9), FLAC (15), PCM16LE (12), PCM16BE (13), AC3 (7)
            audio_cases = [
                ("aac", ["aac"], 2, 14, 1),
                ("vorbis", ["vorbis", "-strict", "-2"], 2, 9, 1),
                ("flac", ["flac"], 2, 15, 1),
                ("pcm_s16le", ["pcm_s16le"], 2, 12, 0),
                ("pcm_s16be", ["pcm_s16be"], 2, 13, 0),
                ("ac3", ["ac3"], 2, 7, 0),
            ]
            for name, enc_args, ch, cid, has_ud in audio_cases:
                out_f = tmp / f"{name}.mkv"
                subprocess.run(
                    [
                        ffmpeg, "-y", "-v", "error",
                        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=1",
                        "-ac", str(ch), "-c:a", *enc_args, str(out_f),
                    ],
                    check=True,
                )
                subprocess.run([str(exe_path), "audio", str(out_f), str(cid), str(ch), str(has_ud)], check=True)

            # H.264-only video should be rejected
            h264 = tmp / "h264.mkv"
            subprocess.run(
                [
                    ffmpeg, "-y", "-v", "error",
                    "-f", "lavfi", "-i", "testsrc=size=160x120:rate=25:duration=1",
                    "-c:v", "libx264", str(h264),
                ],
                check=True,
            )
            subprocess.run([str(exe_path), "reject", str(h264)], check=True)

            # MPEG1 (3, synth) and MSMPEG4v3 (2, aud_spr)
            for name, enc, cid, synth in [("mpeg1", "mpeg1video", 3, 1), ("msmpeg4", "msmpeg4", 2, 0)]:
                vf = tmp / f"{name}.mkv"
                subprocess.run(
                    [
                        ffmpeg, "-y", "-v", "error",
                        "-f", "lavfi", "-i", "testsrc=size=160x120:rate=25:duration=1",
                        "-c:v", enc, str(vf),
                    ],
                    check=True,
                )
                subprocess.run([str(exe_path), "vid", str(vf), str(cid), str(synth)], check=True)

    print("MKV parser: all sanitized host tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
