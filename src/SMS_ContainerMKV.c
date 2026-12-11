/*
#     ___  _ _      ___
#    |    | | |    |
# ___|    |   | ___|    PS2DEV Open Source Project.
#----------------------------------------------------------
# (c) 2005-2026 Eugene Plotnikov <e-plotnikov@operamail.com>
# Licenced under Academic Free License version 2.0
# Review ps2sdk README & LICENSE files for further details.
#
*/
#include "SMS_ContainerMKV.h"
#include "MatroskaParser.h"
#include "SMS_FourCC.h"
#include "SMS_Locale.h"
#include "SMS_FLAC.h"
#include "SMS_Bitio.h"
#include "SMS_Data.h"

#include <limits.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MKV_CACHE_SIZE  65536U
#define MKV_MAX_TRACKS  64
#define MKV_SUB_MAX_LEN 16000U
#define MKV_NAME_MAX    60U

#define MYCONT( c ) (  ( _MKVContainer* )( c ) -> m_pCtx  )
#define MYSTRM( s ) (  ( _MKVStream*    )( s ) -> m_pCtx  )

static char s_pFLAC      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "fLaC";
static char s_pAACMain   [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "/MAIN";
static char s_pAACSSR    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "/SSR";
static char s_pAACLTP    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "/LTP";
static char s_pVMPEG1    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "V_MPEG1";
static char s_pVMPEG2    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "V_MPEG2";
static char s_pVMPEG4SP  [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "V_MPEG4/ISO/SP";
static char s_pVMPEG4ASP [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "V_MPEG4/ISO/ASP";
static char s_pVMPEG4AP  [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "V_MPEG4/ISO/AP";
static char s_pVMSMPEG4  [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "V_MPEG4/MS/V3";
static char s_pVFourCC   [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "V_MS/VFW/FOURCC";
static char s_pMPG1      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "MPG1";
static char s_pMPG2      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "MPG2";
static char s_pAMP3      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_MPEG/L3";
static char s_pAMP2      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_MPEG/L2";
static char s_pAAC3      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_AC3";
static char s_pADTS      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_DTS";
static char s_pAPCMLE    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_PCM/INT/LIT";
static char s_pAPCMBE    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_PCM/INT/BIG";
static char s_pAAAC      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_AAC";
static char s_pAAACSlash [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_AAC/";
static char s_pAVorbis   [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_VORBIS";
static char s_pAFLAC     [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_FLAC";
static char s_pAACM      [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "A_MS/ACM";
static char s_pSUTF8     [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "S_TEXT/UTF8";
static char s_pSASCII    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "S_TEXT/ASCII";

static char s_pFmtLangNm [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "%.3s - %s";
static char s_pFmtStr    [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "%s";
static char s_pFmtLang   [] __attribute__(   (  aligned( 1 ), section( ".data" )  )   ) = "%.3s";

static const int s_Freqs[ 12 ] __attribute__(   (  section( ".rodata" )  )   ) = {
 96000, 88200, 64000, 48000, 44100, 32000,
 24000, 22050, 16000, 12000, 11025,  8000
};

typedef struct _MKVStream {

 unsigned int         m_TrackIdx;
 const unsigned char* m_pCompData;
 unsigned int         m_CompSize;
 unsigned char        m_NeedSeqHdr;

} _MKVStream;

typedef struct _MKVContainer {

 InputStream   m_IO;   /* MUST be first: InputStream* casts back to _MKVContainer*. */
 FileContext*  m_pFileCtx;
 MatroskaFile* m_pMF;
 ulonglong     m_TrackMask;
 int           m_TrackToStm[ MKV_MAX_TRACKS ];
 int           m_VideoTrackIdx;
 unsigned char m_VideoTrackNum;
 char          m_Err[ 128 ];

} _MKVContainer;

static uint16_t _read_le16 ( const unsigned char* apBuf ) {

 return ( uint16_t )apBuf[ 0 ] | (  ( uint16_t )apBuf[ 1 ] << 8  );

}  /* end _read_le16 */

static uint32_t _read_le32 ( const unsigned char* apBuf ) {

 return ( uint32_t )apBuf[ 0 ]         |
        ( ( uint32_t )apBuf[ 1 ] <<  8 ) |
        ( ( uint32_t )apBuf[ 2 ] << 16 ) |
        ( ( uint32_t )apBuf[ 3 ] << 24 );

}  /* end _read_le32 */

static int _mkv_read ( InputStream* apIS, ulonglong aPos, void* apBuf, int aCount ) {

 _MKVContainer* lpMyCont  = ( _MKVContainer* )apIS;
 FileContext*   lpFileCtx = lpMyCont -> m_pFileCtx;
 unsigned int   lWant;
 int            lRead;

 if ( !apBuf && aCount == 0 ) return 0;
 if ( aCount < 0 ) return -1;
 if ( aCount == 0 ) return 0;

 if ( aPos >= ( ulonglong )lpFileCtx -> m_Size ) return 0;

 lWant = ( unsigned int )aCount;
 if ( ( ulonglong )lWant > ( ulonglong )lpFileCtx -> m_Size - aPos )
  lWant = ( unsigned int )( ( ulonglong )lpFileCtx -> m_Size - aPos );

 if ( aPos != ( ulonglong )lpFileCtx -> m_CurPos ) {

  if ( aPos > 0xFFFFFFFFULL ) return -1;

  lpFileCtx -> Seek ( lpFileCtx, ( unsigned int )aPos );

  if ( lpFileCtx -> m_CurPos != ( unsigned int )aPos ) return -1;

 }  /* end if */

 lRead = lpFileCtx -> Read ( lpFileCtx, apBuf, lWant );

 return lRead >= 0 ? lRead : -1;

}  /* end _mkv_read */

static longlong _mkv_scan ( InputStream* apIS, ulonglong aStart, unsigned aSig ) {

 _MKVContainer* lpMyCont  = ( _MKVContainer* )apIS;
 FileContext*   lpFileCtx = lpMyCont -> m_pFileCtx;
 unsigned char  lBuf[ 4096 ];
 uint32_t       lVal = 0;
 ulonglong      lPos = aStart;

 if ( aStart >= ( ulonglong )lpFileCtx -> m_Size || aStart > 0xFFFFFFFFULL ) return -1;

 if ( aStart != ( ulonglong )lpFileCtx -> m_CurPos ) {

  lpFileCtx -> Seek ( lpFileCtx, ( unsigned int )aStart );

  if ( lpFileCtx -> m_CurPos != ( unsigned int )aStart ) return -1;

 }  /* end if */

 while ( lPos < ( ulonglong )lpFileCtx -> m_Size ) {

  int lnRead = lpFileCtx -> Read ( lpFileCtx, lBuf, sizeof ( lBuf ) );
  int i;

  if ( lnRead <= 0 ) break;

  for ( i = 0; i < lnRead; ++i, ++lPos ) {

   lVal = ( lVal << 8 ) | lBuf[ i ];

   if ( lPos >= aStart + 3 && lVal == aSig ) return ( longlong )( lPos - 3 );

  }  /* end for */

 }  /* end while */

 return -1;

}  /* end _mkv_scan */

static unsigned _mkv_getcachesize ( InputStream* apIS ) {

 ( void )apIS;
 return MKV_CACHE_SIZE;

}  /* end _mkv_getcachesize */

static const char* _mkv_geterror ( InputStream* apIS ) {

 return (  ( _MKVContainer* )apIS  ) -> m_Err;

}  /* end _mkv_geterror */

static void* _mkv_memalloc ( InputStream* apIS, size_t aSize ) {

 ( void )apIS;
 return malloc ( aSize );

}  /* end _mkv_memalloc */

static void* _mkv_memrealloc ( InputStream* apIS, void* apMem, size_t aSize ) {

 ( void )apIS;
 return realloc ( apMem, aSize );

}  /* end _mkv_memrealloc */

static void _mkv_memfree ( InputStream* apIS, void* apMem ) {

 ( void )apIS;
 free ( apMem );

}  /* end _mkv_memfree */

static int _mkv_progress ( InputStream* apIS, ulonglong aCur, ulonglong aMax ) {

 ( void )apIS;
 ( void )aCur;
 ( void )aMax;
 return 1;

}  /* end _mkv_progress */

static longlong _mkv_getfilesize ( InputStream* apIS ) {

 return ( longlong )(  ( _MKVContainer* )apIS  ) -> m_pFileCtx -> m_Size;

}  /* end _mkv_getfilesize */

static int64_t _gcd64 ( int64_t aA, int64_t aB ) {

 while ( aB ) {
  int64_t lR = aA % aB;
  aA = aB;
  aB = lR;
 }  /* end while */

 return aA > 0 ? aA : 1;

}  /* end _gcd64 */

static void _calc_frame_rate ( ulonglong aDefDurNs, uint32_t* apRate, uint32_t* apBase ) {

 if ( aDefDurNs == 0 ) {
  *apRate = 25;
  *apBase =  1;
  return;
 }  /* end if */

 if ( aDefDurNs >= 33366665ULL && aDefDurNs <= 33366668ULL ) {
  *apRate = 30000;
  *apBase =  1001;
  return;
 }  /* end if */

 if ( aDefDurNs >= 41708332ULL && aDefDurNs <= 41708335ULL ) {
  *apRate = 24000;
  *apBase =  1001;
  return;
 }  /* end if */

 if ( aDefDurNs >= 16683332ULL && aDefDurNs <= 16683335ULL ) {
  *apRate = 60000;
  *apBase =  1001;
  return;
 }  /* end if */

 {
  int64_t lNum = 1000000000LL;
  int64_t lDen = ( int64_t )aDefDurNs;
  int64_t lG   = _gcd64 ( lNum, lDen );

  lNum /= lG;
  lDen /= lG;

  while (  ( lNum | lDen ) > 0x7FFFFFFFLL  ) {
   lNum >>= 1;
   lDen >>= 1;
  }  /* end while */

  *apRate = lNum > 0 ? ( uint32_t )lNum : 25;
  *apBase = lDen > 0 ? ( uint32_t )lDen :  1;
 }

}  /* end _calc_frame_rate */

static int _copy_user_data ( SMS_CodecContext* apCodecCtx, const void* apData, unsigned int aLen ) {

 if ( !apData || aLen == 0 ) return 1;
 if ( aLen > 32767U ) return 0;

 apCodecCtx -> m_pUserData = calloc (  1, ( aLen + 15 ) & ~15  );
 if ( !apCodecCtx -> m_pUserData ) return 0;

 memcpy ( apCodecCtx -> m_pUserData, apData, aLen );
 apCodecCtx -> m_UserDataLen = ( short )aLen;

 return 1;

}  /* end _copy_user_data */

static int _parse_vorbis_extradata ( SMS_CodecContext* apCodecCtx, const unsigned char* apData, unsigned int aLen ) {

 unsigned int lOff = 1;
 unsigned int lSizes[ 3 ];
 unsigned int lTotal;
 uint8_t*     lpBuf;
 unsigned int i;

 if ( !apData || aLen < 3 || apData[ 0 ] != 2 ) return 0;

 for ( i = 0; i < 2; ++i ) {

  unsigned int lSz = 0;

  while ( 1 ) {

   unsigned char lB;

   if ( lOff >= aLen ) return 0;
   lB   = apData[ lOff++ ];
   lSz += lB;

   if ( lSz > aLen ) return 0;
   if ( lB < 255 ) break;

  }  /* end while */

  lSizes[ i ] = lSz;

 }  /* end for */

 if ( lOff + lSizes[ 0 ] + lSizes[ 1 ] >= aLen ) return 0;

 lSizes[ 2 ] = aLen - lOff - lSizes[ 0 ] - lSizes[ 1 ];
 lTotal      = 12 + lSizes[ 0 ] + lSizes[ 1 ] + lSizes[ 2 ];

 if ( lTotal > 32767U ) return 0;

 lpBuf = ( uint8_t* )calloc (  1, ( lTotal + 15 ) & ~15  );
 if ( !lpBuf ) return 0;

 {
  const unsigned char* lpSrc = apData + lOff;
  uint8_t*             lpDst = lpBuf;

  for ( i = 0; i < 3; ++i ) {
   uint32_t lSz = lSizes[ i ];
   memcpy ( lpDst, &lSz, 4 );
   memcpy ( lpDst + 4, lpSrc, lSz );
   lpDst += 4 + lSz;
   lpSrc += lSz;
  }  /* end for */
 }

 apCodecCtx -> m_pUserData   = lpBuf;
 apCodecCtx -> m_UserDataLen = ( short )lTotal;

 return 1;

}  /* end _parse_vorbis_extradata */

static int _parse_flac_extradata ( SMS_CodecContext* apCodecCtx, const unsigned char* apData, unsigned int aLen ) {

 unsigned int lOff = 4;

 if ( !apData || aLen < 42 || memcmp ( apData, s_pFLAC, 4 ) != 0 ) return 0;

 while ( lOff + 4 <= aLen ) {

  uint32_t lHdr  = (  ( uint32_t )apData[ lOff     ] << 24  ) |
                   (  ( uint32_t )apData[ lOff + 1 ] << 16  ) |
                   (  ( uint32_t )apData[ lOff + 2 ] <<  8  ) |
                      ( uint32_t )apData[ lOff + 3 ];
  int      lfLast = ( int )( lHdr >> 31 );
  int      lType  = ( int )( ( lHdr >> 24 ) & 0x7F );
  uint32_t lSize  = lHdr & 0x00FFFFFFU;

  lOff += 4;

  if ( lSize > aLen - lOff ) return 0;

  if ( lType == 0 && lSize == 34 ) {

   FLACData       lData;
   SMS_BitContext lCtx;

   memset ( &lData, 0, sizeof ( lData ) );
   SMS_InitGetBits ( &lCtx, ( void* )( apData + lOff ), 272 );

   lData.m_MinBlockSz        = SMS_GetBits ( &lCtx, 16 );
   lData.m_MaxBlockSz        = SMS_GetBits ( &lCtx, 16 );
   lData.m_MinFrameSz        = SMS_GetBits ( &lCtx, 24 );
   lData.m_MaxFrameSz        = SMS_GetBits ( &lCtx, 24 );
   lData.m_Info.m_SampleRate = SMS_GetBits ( &lCtx, 20 );
   lData.m_Info.m_nChannels  = SMS_GetBits ( &lCtx,  3 ) + 1;
   lData.m_BPS               = SMS_GetBits ( &lCtx,  5 ) + 1;

   if ( lData.m_Info.m_SampleRate <= 0 ||
        lData.m_Info.m_nChannels  <  1 ||
        lData.m_Info.m_nChannels  >  2
   ) return 0;

   apCodecCtx -> m_pUserData = calloc (  1, ( sizeof ( lData ) + 15 ) & ~15  );
   if ( !apCodecCtx -> m_pUserData ) return 0;

   *( FLACData* )apCodecCtx -> m_pUserData = lData;
   apCodecCtx -> m_UserDataLen             = ( short )sizeof ( lData );
   apCodecCtx -> m_SampleRate              = lData.m_Info.m_SampleRate;
   apCodecCtx -> m_Channels                = ( short )lData.m_Info.m_nChannels;

   return 1;

  }  /* end if */

  lOff += lSize;
  if ( lfLast ) break;

 }  /* end while */

 return 0;

}  /* end _parse_flac_extradata */

static int _synth_aac_extradata ( SMS_CodecContext* apCodecCtx, const char* apCodecID, int aSampleRate, int aChannels ) {

 int      lObjType = 2;   /* LC default */
 int      lSRIdx   = -1;
 int      i;
 uint8_t* lpBuf;

 if ( !apCodecID ) return 0;

 if ( strstr ( apCodecID, s_pAACMain ) ) lObjType = 1;
 else if ( strstr ( apCodecID, s_pAACSSR ) ) lObjType = 3;
 else if ( strstr ( apCodecID, s_pAACLTP ) ) lObjType = 4;

 for ( i = 0; i < 12; ++i ) {
  if ( s_Freqs[ i ] == aSampleRate ) {
   lSRIdx = i;
   break;
  }  /* end if */
 }  /* end for */

 if ( lSRIdx < 0 || aChannels < 1 || aChannels > 7 ) return 0;

 lpBuf = ( uint8_t* )calloc ( 1, 16 );
 if ( !lpBuf ) return 0;

 lpBuf[ 0 ] = ( uint8_t )( ( lObjType << 3 ) | ( lSRIdx >> 1 ) );
 lpBuf[ 1 ] = ( uint8_t )( ( ( lSRIdx & 1 ) << 7 ) | ( aChannels << 3 ) );

 apCodecCtx -> m_pUserData   = lpBuf;
 apCodecCtx -> m_UserDataLen = 2;

 return 1;

}  /* end _synth_aac_extradata */

static char* _build_track_name ( const TrackInfo* apTI ) {

 const char* lpName = apTI -> Name;
 const char* lpLang = apTI -> Language;
 char        lBuf[ MKV_NAME_MAX + 1 ];
 char*       retVal;

 if ( lpName && lpName[ 0 ] && lpLang && lpLang[ 0 ] ) {
  snprintf ( lBuf, sizeof ( lBuf ), s_pFmtLangNm, lpLang, lpName );
 } else if ( lpName && lpName[ 0 ] ) {
  snprintf ( lBuf, sizeof ( lBuf ), s_pFmtStr, lpName );
 } else if ( lpLang && lpLang[ 0 ] ) {
  snprintf ( lBuf, sizeof ( lBuf ), s_pFmtLang, lpLang );
 } else {
  return NULL;
 }  /* end else */

 lBuf[ MKV_NAME_MAX ] = '\x00';
 retVal = ( char* )malloc ( strlen ( lBuf ) + 1 );
 if ( retVal ) strcpy ( retVal, lBuf );

 return retVal;

}  /* end _build_track_name */

static int _is_mpeg12_seq_hdr ( const unsigned char* apBuf, unsigned int aLen ) {

 return aLen >= 4 &&
        apBuf[ 0 ] == 0x00 &&
        apBuf[ 1 ] == 0x00 &&
        apBuf[ 2 ] == 0x01 &&
        apBuf[ 3 ] == 0xB3;

}  /* end _is_mpeg12_seq_hdr */

static int _is_blank_sub ( const unsigned char* apData, unsigned int aLen ) {

 unsigned int i;

 for ( i = 0; i < aLen; ++i ) {

  unsigned char lC = apData[ i ];

  if ( lC == '\x00' ) break;
  if ( lC != ' ' && lC != '\t' && lC != '\r' && lC != '\n' ) return 0;

 }  /* end for */

 return 1;

}  /* end _is_blank_sub */

static int _setup_video_stream ( SMS_Container* apCont, _MKVContainer* apMyCont, unsigned int aTrackIdx, const TrackInfo* apTI ) {

 SMS_CodecID          lID        = SMS_CodecID_NULL;
 uint32_t             lTag       = 0;
 unsigned int         lW         = apTI -> AV.Video.PixelWidth;
 unsigned int         lH         = apTI -> AV.Video.PixelHeight;
 const unsigned char* lpExtra    = ( const unsigned char* )apTI -> CodecPrivate;
 unsigned int         lExtraLen  = apTI -> CodecPrivateSize;
 SMS_Stream*          lpStm;
 SMS_CodecContext*    lpCodecCtx;
 _MKVStream*          lpMyStm;

 if ( !strcmp ( apTI -> CodecID, s_pVMPEG1 ) ) {

  lID  = SMS_CodecID_MPEG1;
  lTag = SMS_MKTAG( 'm', 'p', 'g', '1' );

 } else if ( !strcmp ( apTI -> CodecID, s_pVMPEG2 ) ) {

  lID  = SMS_CodecID_MPEG2;
  lTag = SMS_MKTAG( 'm', 'p', 'g', '2' );

 } else if ( !strcmp ( apTI -> CodecID, s_pVMPEG4SP  ) ||
             !strcmp ( apTI -> CodecID, s_pVMPEG4ASP ) ||
             !strcmp ( apTI -> CodecID, s_pVMPEG4AP  )
 ) {

  lID  = SMS_CodecID_MPEG4;
  lTag = SMS_MKTAG( 'm', 'p', '4', 'v' );

 } else if ( !strcmp ( apTI -> CodecID, s_pVMSMPEG4 ) ) {

  lID  = SMS_CodecID_MSMPEG4V3;
  lTag = SMS_MKTAG( 'D', 'I', 'V', '3' );

 } else if ( !strcmp ( apTI -> CodecID, s_pVFourCC ) && lpExtra && lExtraLen >= 40 ) {

  lTag = SMS_GetFourCC ( ( const char* )( lpExtra + 16 ) );
  lID  = SMS_CodecGetID ( SMS_CodecTypeVideo, lTag );

  if ( lID == SMS_CodecID_NULL ) {
   if ( !strncasecmp ( ( const char* )( lpExtra + 16 ), s_pMPG1, 4 ) ) lID = SMS_CodecID_MPEG1;
   else if ( !strncasecmp ( ( const char* )( lpExtra + 16 ), s_pMPG2, 4 ) ) lID = SMS_CodecID_MPEG2;
  }  /* end if */

  if ( lW == 0 ) lW = _read_le32 ( lpExtra + 4 );
  if ( lH == 0 ) lH = _read_le32 ( lpExtra + 8 );

  if ( lExtraLen > 40 &&
       ( lID == SMS_CodecID_MPEG4 || lID == SMS_CodecID_MPEG1 || lID == SMS_CodecID_MPEG2 ) &&
       lpExtra[ 40 ] == 0x00 && lpExtra[ 41 ] == 0x00 && lpExtra[ 42 ] == 0x01
  ) {
   lpExtra   += 40;
   lExtraLen -= 40;
  } else {
   lpExtra   = NULL;
   lExtraLen = 0;
  }  /* end else */

 }  /* end if */

 if ( lID == SMS_CodecID_NULL || lW == 0 || lH == 0 ) return 0;

 lpStm      = ( SMS_Stream*       )calloc (  1, sizeof ( SMS_Stream ) + sizeof ( _MKVStream )  );
 lpCodecCtx = lpStm ? ( SMS_CodecContext* )calloc (  1, sizeof ( SMS_CodecContext )  ) : NULL;

 if ( !lpStm || !lpCodecCtx ) {
  if ( lpStm ) free ( lpStm );
  return -1;
 }  /* end if */

 lpMyStm = ( _MKVStream* )(  ( char* )lpStm + sizeof ( SMS_Stream )  );

 lpStm -> m_pCodec = lpCodecCtx;
 lpStm -> m_pCtx   = lpMyStm;
 lpStm -> m_Flags |= SMS_STRM_FLAGS_VIDEO;
 lpStm -> m_ID     = apTI -> Number;

 lpCodecCtx -> m_Type   = SMS_CodecTypeVideo;
 lpCodecCtx -> m_ID     = lID;
 lpCodecCtx -> m_Tag    = lTag;
 lpCodecCtx -> m_Width  = ( int32_t )lW;
 lpCodecCtx -> m_Height = ( int32_t )lH;

 _calc_frame_rate ( apTI -> DefaultDuration, &lpCodecCtx -> m_FrameRate, &lpCodecCtx -> m_FrameRateBase );
 lpStm -> m_RealFrameRate     = lpCodecCtx -> m_FrameRate;
 lpStm -> m_RealFrameRateBase = lpCodecCtx -> m_FrameRateBase;

 SMSContainer_SetPTSInfo ( lpStm, 1, 1000 );

 if ( lExtraLen > 0 && lpExtra ) {
  if (  !_copy_user_data ( lpCodecCtx, lpExtra, lExtraLen )  ) {
   free ( lpCodecCtx );
   free ( lpStm );
   return -1;
  }  /* end if */
 }  /* end if */

 lpMyStm -> m_TrackIdx = aTrackIdx;

 if ( apTI -> CompEnabled && apTI -> CompMethod == COMP_PREPEND && apTI -> CompMethodPrivateSize > 0 ) {
  lpMyStm -> m_pCompData = ( const unsigned char* )apTI -> CompMethodPrivate;
  lpMyStm -> m_CompSize  = apTI -> CompMethodPrivateSize;
 }  /* end if */

 if (  ( lID == SMS_CodecID_MPEG1 || lID == SMS_CodecID_MPEG2 ) &&
       lpCodecCtx -> m_pUserData && lpCodecCtx -> m_UserDataLen >= 4 &&
       _is_mpeg12_seq_hdr ( ( const unsigned char* )lpCodecCtx -> m_pUserData, ( unsigned int )lpCodecCtx -> m_UserDataLen )
 ) lpMyStm -> m_NeedSeqHdr = 1;

 apMyCont -> m_TrackToStm[ aTrackIdx ]         = ( int )apCont -> m_nStm;
 apMyCont -> m_VideoTrackIdx                   = ( int )aTrackIdx;
 apMyCont -> m_VideoTrackNum                   = apTI -> Number;
 apCont   -> m_pStm[ apCont -> m_nStm++ ]      = lpStm;

 return 1;

}  /* end _setup_video_stream */

static int _setup_audio_stream ( SMS_Container* apCont, _MKVContainer* apMyCont, unsigned int aTrackIdx, const TrackInfo* apTI ) {

 SMS_CodecID          lID         = SMS_CodecID_NULL;
 uint32_t             lTag        = 0;
 int                  lSampleRate = mkv_TruncFloat ( apTI -> AV.Audio.SamplingFreq );
 int                  lChannels   = apTI -> AV.Audio.Channels;
 int                  lBitDepth   = apTI -> AV.Audio.BitDepth ? apTI -> AV.Audio.BitDepth : 16;
 int                  lBitRate    = 0;
 int                  lBlockAlign = 0;
 const unsigned char* lpExtra     = ( const unsigned char* )apTI -> CodecPrivate;
 unsigned int         lExtraLen   = apTI -> CodecPrivateSize;
 int                  lParsedExtra = 0;
 SMS_Stream*          lpStm;
 SMS_CodecContext*    lpCodecCtx;
 _MKVStream*          lpMyStm;

 if ( lSampleRate <= 0 || lChannels <= 0 ) return 0;

 lpStm      = ( SMS_Stream*       )calloc (  1, sizeof ( SMS_Stream ) + sizeof ( _MKVStream )  );
 lpCodecCtx = lpStm ? ( SMS_CodecContext* )calloc (  1, sizeof ( SMS_CodecContext )  ) : NULL;

 if ( !lpStm || !lpCodecCtx ) {
  if ( lpStm ) free ( lpStm );
  return -1;
 }  /* end if */

 if ( !strcmp ( apTI -> CodecID, s_pAMP3 ) ) {

  lID  = SMS_CodecID_MP3;
  lTag = 0x00000055;

 } else if ( !strcmp ( apTI -> CodecID, s_pAMP2 ) ) {

  lID  = SMS_CodecID_MP2;
  lTag = 0x00000050;

 } else if ( !strcmp ( apTI -> CodecID, s_pAAC3 ) ) {

  lID  = SMS_CodecID_AC3;
  lTag = 0x00002000;

 } else if ( !strcmp ( apTI -> CodecID, s_pADTS ) ) {

  lID  = SMS_CodecID_DTS;
  lTag = 0x00002001;

 } else if ( !strcmp ( apTI -> CodecID, s_pAPCMLE ) ) {

  if ( apTI -> AV.Audio.BitDepth == 16 ) {
   lID       = SMS_CodecID_PCM16LE;
   lTag      = 0x00000001;
   lBitDepth = 16;
   lBitRate  = lSampleRate * lChannels * 16;
  }  /* end if */

 } else if ( !strcmp ( apTI -> CodecID, s_pAPCMBE ) ) {

  if ( apTI -> AV.Audio.BitDepth == 16 ) {
   lID       = SMS_CodecID_PCM16BE;
   lTag      = SMS_MKTAG( 'p', 'c', 'm', ' ' );
   lBitDepth = 16;
   lBitRate  = lSampleRate * lChannels * 16;
  }  /* end if */

 } else if ( !strcmp ( apTI -> CodecID, s_pAAAC ) || !strncmp ( apTI -> CodecID, s_pAAACSlash, 6 ) ) {

  lID  = SMS_CodecID_AAC;
  lTag = 0x6134706D;

  if ( lpExtra && lExtraLen > 0 ) {
   if (  !_copy_user_data ( lpCodecCtx, lpExtra, lExtraLen )  ) goto fail;
   lParsedExtra = 1;
  } else if (  !_synth_aac_extradata ( lpCodecCtx, apTI -> CodecID, lSampleRate, lChannels )  ) {
   lID = SMS_CodecID_NULL;
  } else {
   lParsedExtra = 1;
  }  /* end else */

 } else if ( !strcmp ( apTI -> CodecID, s_pAVorbis ) ) {

  if ( lChannels >= 1 && lChannels <= 2 && _parse_vorbis_extradata ( lpCodecCtx, lpExtra, lExtraLen ) ) {
   lID          = SMS_CodecID_OGGV;
   lTag         = 0x0000674F;
   lBitDepth    = 16;
   lParsedExtra = 1;
  }  /* end if */

 } else if ( !strcmp ( apTI -> CodecID, s_pAFLAC ) ) {

  if ( _parse_flac_extradata ( lpCodecCtx, lpExtra, lExtraLen ) ) {
   lID          = SMS_CodecID_FLAC;
   lTag         = SMS_MKTAG( 'f', 'L', 'a', 'C' );
   lSampleRate  = lpCodecCtx -> m_SampleRate;
   lChannels    = lpCodecCtx -> m_Channels;
   lBitDepth    = 16;
   lParsedExtra = 1;
  }  /* end if */

 } else if ( !strcmp ( apTI -> CodecID, s_pAACM ) && lpExtra && lExtraLen >= 16 ) {

  uint16_t lFmtTag = _read_le16 ( lpExtra );
  lID = SMS_CodecGetID ( SMS_CodecTypeAudio, lFmtTag );

  if ( lID != SMS_CodecID_NULL ) {

   lTag        = lFmtTag;
   lChannels   = ( int )_read_le16 ( lpExtra + 2 );
   lSampleRate = ( int )_read_le32 ( lpExtra + 4 );
   lBitRate    = ( int )_read_le32 ( lpExtra + 8 ) * 8;
   lBlockAlign = ( int )_read_le16 ( lpExtra + 12 );
   lBitDepth   = ( int )_read_le16 ( lpExtra + 14 );

   if ( lChannels <= 0 || lSampleRate <= 0 ) lID = SMS_CodecID_NULL;

   if ( lID != SMS_CodecID_NULL && lExtraLen > 18 ) {
    unsigned int lCBSize = _read_le16 ( lpExtra + 16 );
    if ( lCBSize > lExtraLen - 18 ) lCBSize = lExtraLen - 18;
    if ( lCBSize > 0 && !_copy_user_data ( lpCodecCtx, lpExtra + 18, lCBSize ) ) goto fail;
   }  /* end if */

   lParsedExtra = 1;

  }  /* end if */

 }  /* end if */

 ( void )lParsedExtra;

 if ( lID == SMS_CodecID_NULL ) {
fail:
  if ( lpCodecCtx -> m_pUserData ) free ( lpCodecCtx -> m_pUserData );
  free ( lpCodecCtx );
  free ( lpStm );
  return 0;
 }  /* end if */

 lpMyStm = ( _MKVStream* )(  ( char* )lpStm + sizeof ( SMS_Stream )  );

 lpStm -> m_pCodec     = lpCodecCtx;
 lpStm -> m_pCtx       = lpMyStm;
 lpStm -> m_Flags     |= SMS_STRM_FLAGS_AUDIO;
 lpStm -> m_SampleRate = lSampleRate;
 lpStm -> m_ID         = apTI -> Number;
 lpStm -> m_pName      = _build_track_name ( apTI );

 lpCodecCtx -> m_Type          = SMS_CodecTypeAudio;
 lpCodecCtx -> m_ID            = lID;
 lpCodecCtx -> m_Tag           = lTag;
 lpCodecCtx -> m_SampleRate    = lSampleRate;
 lpCodecCtx -> m_Channels      = ( short )lChannels;
 lpCodecCtx -> m_BitsPerSample = ( short )lBitDepth;
 lpCodecCtx -> m_BitRate       = lBitRate;
 lpCodecCtx -> m_BlockAlign    = ( short )lBlockAlign;

 SMSContainer_SetPTSInfo ( lpStm, 1, 1000 );

 lpMyStm -> m_TrackIdx = aTrackIdx;

 if ( apTI -> CompEnabled && apTI -> CompMethod == COMP_PREPEND && apTI -> CompMethodPrivateSize > 0 ) {
  lpMyStm -> m_pCompData = ( const unsigned char* )apTI -> CompMethodPrivate;
  lpMyStm -> m_CompSize  = apTI -> CompMethodPrivateSize;
 }  /* end if */

 apMyCont -> m_TrackToStm[ aTrackIdx ]    = ( int )apCont -> m_nStm;
 apCont   -> m_pStm[ apCont -> m_nStm++ ] = lpStm;

 return 1;

}  /* end _setup_audio_stream */

static int _setup_sub_stream ( SMS_Container* apCont, _MKVContainer* apMyCont, unsigned int aTrackIdx, const TrackInfo* apTI ) {

 SMS_Stream*       lpStm;
 SMS_CodecContext* lpCodecCtx;
 _MKVStream*       lpMyStm;

 if ( strcmp ( apTI -> CodecID, s_pSUTF8 ) && strcmp ( apTI -> CodecID, s_pSASCII ) )
  return 0;

 lpStm      = ( SMS_Stream*       )calloc (  1, sizeof ( SMS_Stream ) + sizeof ( _MKVStream )  );
 lpCodecCtx = lpStm ? ( SMS_CodecContext* )calloc (  1, sizeof ( SMS_CodecContext )  ) : NULL;

 if ( !lpStm || !lpCodecCtx ) {
  if ( lpStm ) free ( lpStm );
  return -1;
 }  /* end if */

 lpMyStm = ( _MKVStream* )(  ( char* )lpStm + sizeof ( SMS_Stream )  );

 lpStm -> m_pCodec = lpCodecCtx;
 lpStm -> m_pCtx   = lpMyStm;
 lpStm -> m_Flags |= SMS_STRM_FLAGS_SUBTL;
 lpStm -> m_ID     = apTI -> Number;
 lpStm -> m_pName  = _build_track_name ( apTI );

 lpCodecCtx -> m_Type = SMS_CodecTypeUnknown;
 lpCodecCtx -> m_ID   = SMS_CodecID_SUBRIP;
 lpCodecCtx -> m_Tag  = SMS_MKTAG( 'S', 'R', 'T', ' ' );

 SMSContainer_SetPTSInfo ( lpStm, 1, 1000 );

 lpMyStm -> m_TrackIdx = aTrackIdx;

 if ( apTI -> CompEnabled && apTI -> CompMethod == COMP_PREPEND && apTI -> CompMethodPrivateSize > 0 ) {
  lpMyStm -> m_pCompData = ( const unsigned char* )apTI -> CompMethodPrivate;
  lpMyStm -> m_CompSize  = apTI -> CompMethodPrivateSize;
 }  /* end if */

 apMyCont -> m_TrackToStm[ aTrackIdx ]    = ( int )apCont -> m_nStm;
 apCont   -> m_pStm[ apCont -> m_nStm++ ] = lpStm;

 return 1;

}  /* end _setup_sub_stream */

static int _ReadPacket ( SMS_Container* apCont, int* apIdx ) {

 _MKVContainer* lpMyCont = MYCONT( apCont );

 while ( 1 ) {

  unsigned int  lMkvTrk    = 0;
  ulonglong     lStartNs   = 0;
  ulonglong     lEndNs     = 0;
  ulonglong     lFilePos   = 0;
  unsigned int  lFrameSize = 0;
  char*         lpFrameData = NULL;
  unsigned int  lFrameFlags = 0;
  longlong      lDiscard   = 0;
  int           lStmIdx;
  SMS_Stream*   lpStm;
  _MKVStream*   lpMyStm;
  SMS_CodecContext* lpCodec;
  SMS_AVPacket* lpPkt;

  if ( mkv_ReadFrame (
        lpMyCont -> m_pMF, lpMyCont -> m_TrackMask,
        &lMkvTrk, &lStartNs, &lEndNs, &lFilePos,
        &lFrameSize, &lpFrameData, &lFrameFlags, &lDiscard
       ) < 0
  ) return -1;

  ( void )lFilePos;
  ( void )lDiscard;

  lStmIdx = lMkvTrk < MKV_MAX_TRACKS ? lpMyCont -> m_TrackToStm[ lMkvTrk ] : -1;

  if ( lStmIdx < 0 || !apCont -> m_pStm[ lStmIdx ] || !apCont -> m_pStm[ lStmIdx ] -> m_pPktBuf ) {
   free ( lpFrameData );
   continue;
  }  /* end if */

  lpStm   = apCont -> m_pStm[ lStmIdx ];
  lpMyStm = MYSTRM( lpStm );
  lpCodec = lpStm -> m_pCodec;

  if ( lpStm -> m_Flags & SMS_STRM_FLAGS_SUBTL ) {

   unsigned int lTotal = lpMyStm -> m_CompSize + lFrameSize;
   unsigned int lCopy  = lTotal > MKV_SUB_MAX_LEN ? MKV_SUB_MAX_LEN : lTotal;
   unsigned int lComp  = lpMyStm -> m_CompSize < lCopy ? lpMyStm -> m_CompSize : lCopy;
   unsigned int lPay   = lCopy - lComp;

   if ( lCopy == 0 ||
        ( lComp == 0 && _is_blank_sub ( ( const unsigned char* )lpFrameData, lPay ) )
   ) {
    free ( lpFrameData );
    continue;
   }  /* end if */

   lpPkt = apCont -> AllocPacket ( lpStm -> m_pPktBuf, ( int )lCopy );
   if ( !lpPkt ) {
    free ( lpFrameData );
    return -1;
   }  /* end if */

   if ( lComp ) memcpy ( lpPkt -> m_pData, lpMyStm -> m_pCompData, lComp );
   if ( lPay  ) memcpy ( lpPkt -> m_pData + lComp, lpFrameData, lPay );

   free ( lpFrameData );

   lpPkt -> m_StmIdx   = ( uint32_t )lStmIdx;
   lpPkt -> m_Flags   |= SMS_PKT_FLAG_SUB;
   lpPkt -> m_PTS      = ( int64_t )( lStartNs / 1000000ULL );
   lpPkt -> m_DTS      = lpPkt -> m_PTS;
   lpPkt -> m_Duration = ( !( lFrameFlags & FRAME_UNKNOWN_END ) && lEndNs > lStartNs )
                         ? ( int32_t )( ( lEndNs - lStartNs ) / 1000000ULL )
                         : 3000;

   *apIdx = lStmIdx;

   return ( int )lCopy;

  } else {

   unsigned int lSeqLen = 0;
   unsigned int lTotal;
   unsigned int lPad;
   uint8_t*     lpDst;

   if ( lpMyStm -> m_NeedSeqHdr && lpCodec -> m_pUserData && lpCodec -> m_UserDataLen > 0 ) {
    int lfHasSeq = 0;
    if ( lpMyStm -> m_CompSize >= 4 )
     lfHasSeq = _is_mpeg12_seq_hdr ( lpMyStm -> m_pCompData, lpMyStm -> m_CompSize );
    else if ( lpMyStm -> m_CompSize == 0 )
     lfHasSeq = _is_mpeg12_seq_hdr ( ( const unsigned char* )lpFrameData, lFrameSize );

    if ( !lfHasSeq ) lSeqLen = ( unsigned int )lpCodec -> m_UserDataLen;
    lpMyStm -> m_NeedSeqHdr = 0;
   }  /* end if */

   if ( lFrameSize > 0x7FFFFFFFU - lSeqLen - lpMyStm -> m_CompSize ) {
    free ( lpFrameData );
    return -1;
   }  /* end if */

   lTotal = lSeqLen + lpMyStm -> m_CompSize + lFrameSize;

   if ( lTotal == 0 ) {
    free ( lpFrameData );
    continue;
   }  /* end if */

   lpPkt = apCont -> AllocPacket ( lpStm -> m_pPktBuf, ( int )lTotal );
   if ( !lpPkt ) {
    free ( lpFrameData );
    return -1;
   }  /* end if */

   lpDst = lpPkt -> m_pData;
   if ( lSeqLen ) {
    memcpy ( lpDst, lpCodec -> m_pUserData, lSeqLen );
    lpDst += lSeqLen;
   }  /* end if */
   if ( lpMyStm -> m_CompSize ) {
    memcpy ( lpDst, lpMyStm -> m_pCompData, lpMyStm -> m_CompSize );
    lpDst += lpMyStm -> m_CompSize;
   }  /* end if */
   if ( lFrameSize ) memcpy ( lpDst, lpFrameData, lFrameSize );

   lPad = ( ( lTotal + 15U ) & ~15U ) - lTotal;
   if ( lPad ) memset ( lpPkt -> m_pData + lTotal, 0, lPad );

   free ( lpFrameData );

   lpPkt -> m_StmIdx = ( uint32_t )lStmIdx;

   if ( lpCodec -> m_Type == SMS_CodecTypeVideo ) {
    lpPkt -> m_PTS = ( int64_t )( lStartNs / 1000000ULL );
    lpPkt -> m_DTS = lpPkt -> m_PTS;
    if ( lFrameFlags & FRAME_KF ) lpPkt -> m_Flags |= SMS_PKT_FLAG_KEY;
   } else {
    lpPkt -> m_Flags |= SMS_PKT_FLAG_KEY;
    if ( lFrameFlags & FRAME_UNKNOWN_START )
     lpPkt -> m_PTS = lpPkt -> m_DTS = SMS_NOPTS_VALUE;
    else
     lpPkt -> m_PTS = lpPkt -> m_DTS = ( int64_t )( lStartNs / 1000000ULL );
   }  /* end else */

   if ( !( lFrameFlags & FRAME_UNKNOWN_END ) && lEndNs > lStartNs )
    lpPkt -> m_Duration = ( int32_t )( ( lEndNs - lStartNs ) / 1000000ULL );

   *apIdx = lStmIdx;

   return ( int )lTotal;

  }  /* end else */

 }  /* end while */

}  /* end _ReadPacket */

static int _Seek ( SMS_Container* apCont, int anIdx, int aDir, uint32_t aPos ) {

 _MKVContainer* lpMyCont  = MYCONT( apCont );
 MatroskaFile*  lpMF      = lpMyCont -> m_pMF;
 ulonglong      lTargetNs = ( ulonglong )aPos * 1000000ULL;
 uint32_t       i;

 ( void )anIdx;

 if ( aDir > 0 &&
      apCont -> m_Duration > 0 &&
      apCont -> m_Duration != 0x7FFFFFFFFFFFFFFFLL &&
      ( int64_t )aPos >= apCont -> m_Duration
 ) return 0;

 if ( aDir <= 0 && aPos == 0 ) {

  mkv_Seek ( lpMF, 0, 0 );

 } else {

  Cue*      lpCues  = NULL;
  unsigned  lnCues  = 0;
  ulonglong lSeekNs = lTargetNs;

  mkv_GetCues ( lpMF, &lpCues, &lnCues );

  if ( lnCues > 0 ) {
   ulonglong lKey = ( aDir > 0 ) ? lTargetNs : ( lTargetNs + 1ULL );
   unsigned  lLo  = 0;
   unsigned  lHi  = lnCues;
   unsigned  lIdx;

   while ( lLo < lHi ) {
    unsigned lMid = lLo + ( ( lHi - lLo ) >> 1 );
    if ( lpCues[ lMid ].Time < lKey )
     lLo = lMid + 1;
    else
     lHi = lMid;
   }  /* end while */

   if ( aDir > 0 ) {
    if ( lLo >= lnCues ) return 0;
    lSeekNs = lpCues[ lLo ].Time;
    for ( lIdx = lLo; lIdx < lnCues; ++lIdx ) {
     if ( lpCues[ lIdx ].Track == lpMyCont -> m_VideoTrackNum || lpCues[ lIdx ].Track == 0 ) {
      lSeekNs = lpCues[ lIdx ].Time;
      break;
     }  /* end if */
    }  /* end for */
   } else if ( lLo == 0 ) {
    lSeekNs = 0;
   } else {
    lIdx    = lLo - 1;
    lSeekNs = lpCues[ lIdx ].Time;
    while ( 1 ) {
     if ( lpCues[ lIdx ].Track == lpMyCont -> m_VideoTrackNum || lpCues[ lIdx ].Track == 0 ) {
      lSeekNs = lpCues[ lIdx ].Time;
      break;
     }  /* end if */
     if ( lIdx == 0 ) break;
     --lIdx;
    }  /* end while */
   }  /* end else */
  }  /* end if */

  mkv_Seek ( lpMF, lSeekNs, 0 );

 }  /* end else */

 for ( i = 0; i < apCont -> m_nStm; ++i ) {
  SMS_Stream* lpStm = apCont -> m_pStm[ i ];
  if ( lpStm && lpStm -> m_pCodec &&
       ( lpStm -> m_pCodec -> m_ID == SMS_CodecID_MPEG1 || lpStm -> m_pCodec -> m_ID == SMS_CodecID_MPEG2 ) &&
       lpStm -> m_pCodec -> m_pUserData && lpStm -> m_pCodec -> m_UserDataLen >= 4 &&
       _is_mpeg12_seq_hdr ( ( const unsigned char* )lpStm -> m_pCodec -> m_pUserData, ( unsigned int )lpStm -> m_pCodec -> m_UserDataLen )
  ) MYSTRM( lpStm ) -> m_NeedSeqHdr = 1;
 }  /* end for */

 if ( aDir > 0 && mkv_GetLowestQTimecode ( lpMF ) == ( ulonglong )-1 ) return 0;

 return 1;

}  /* end _Seek */

static void _Destroy ( SMS_Container* apCont, int afAll ) {

 _MKVContainer* lpMyCont = MYCONT( apCont );

 if ( lpMyCont && lpMyCont -> m_pMF ) {
  mkv_Close ( lpMyCont -> m_pMF );
  lpMyCont -> m_pMF = NULL;
 }  /* end if */

 SMS_DestroyContainer ( apCont, afAll );

}  /* end _Destroy */

int SMS_GetContainerMKV ( SMS_Container* apCont ) {

 FileContext*   lpFileCtx = apCont -> m_pFileCtx;
 unsigned char  lMagic[ 4 ];
 _MKVContainer* lpMyCont;
 MatroskaFile*  lpMF;
 SegmentInfo*   lpSeg;
 unsigned int   lnTracks, t;
 int            lPass;
 int            lfHaveVideo = 0;
 int            lfHaveAudio = 0;
 int            lfMPEG12    = 0;
 int64_t        lDuration   = 0;

 if (  ( int )lpFileCtx <= 0  ) return 0;
 if ( lpFileCtx -> m_Size < 4 ) return 0;

 if ( lpFileCtx -> Read ( lpFileCtx, lMagic, 4 ) != 4 ) return 0;
 if ( lMagic[ 0 ] != 0x1A || lMagic[ 1 ] != 0x45 ||
      lMagic[ 2 ] != 0xDF || lMagic[ 3 ] != 0xA3
 ) return 0;

 lpFileCtx -> Seek ( lpFileCtx, 0 );

 lpMyCont = ( _MKVContainer* )calloc (  1, sizeof ( _MKVContainer )  );
 if ( !lpMyCont ) return 0;

 lpMyCont -> m_IO.read         = _mkv_read;
 lpMyCont -> m_IO.scan         = _mkv_scan;
 lpMyCont -> m_IO.getcachesize = _mkv_getcachesize;
 lpMyCont -> m_IO.geterror     = _mkv_geterror;
 lpMyCont -> m_IO.memalloc     = _mkv_memalloc;
 lpMyCont -> m_IO.memrealloc   = _mkv_memrealloc;
 lpMyCont -> m_IO.memfree      = _mkv_memfree;
 lpMyCont -> m_IO.progress     = _mkv_progress;
 lpMyCont -> m_IO.getfilesize  = _mkv_getfilesize;
 lpMyCont -> m_pFileCtx        = lpFileCtx;
 lpMyCont -> m_VideoTrackIdx   = -1;

 for ( t = 0; t < MKV_MAX_TRACKS; ++t ) lpMyCont -> m_TrackToStm[ t ] = -1;

 lpMF = mkv_Open ( &lpMyCont -> m_IO, lpMyCont -> m_Err, sizeof ( lpMyCont -> m_Err ) );
 if ( !lpMF ) {
  free ( lpMyCont );
  lpFileCtx -> Seek ( lpFileCtx, 0 );
  return 0;
 }  /* end if */

 lpMyCont -> m_pMF = lpMF;
 apCont   -> m_pCtx = lpMyCont;

 lnTracks = mkv_GetNumTracks ( lpMF );
 if ( lnTracks > MKV_MAX_TRACKS ) lnTracks = MKV_MAX_TRACKS;

 /* Pass 0: first supported video track.
  * Pass 1-2: supported audio tracks (default tracks first).
  * Pass 3-4: supported SubRip subtitle tracks (default tracks first). */
 for ( lPass = 0; lPass < 5 && apCont -> m_nStm < SMS_MAX_STREAMS - 1; ++lPass ) {

  for ( t = 0; t < lnTracks && apCont -> m_nStm < SMS_MAX_STREAMS - 1; ++t ) {

   TrackInfo* lpTI = mkv_GetTrackInfo ( lpMF, t );
   int        lRes = 0;

   if ( !lpTI || lpMyCont -> m_TrackToStm[ t ] >= 0 ) continue;
   if ( lpTI -> CompEnabled && lpTI -> CompMethod != COMP_PREPEND ) continue;

   if ( lPass == 0 ) {
    if ( lpTI -> Type != TT_VIDEO || lfHaveVideo ) continue;
    lRes = _setup_video_stream ( apCont, lpMyCont, t, lpTI );
    if ( lRes < 0 ) goto fail;
    if ( lRes > 0 ) {
     SMS_CodecID lVID = apCont -> m_pStm[ apCont -> m_nStm - 1 ] -> m_pCodec -> m_ID;
     lfHaveVideo = 1;
     if ( lVID == SMS_CodecID_MPEG1 || lVID == SMS_CodecID_MPEG2 ) lfMPEG12 = 1;
    }  /* end if */
   } else if ( lPass == 1 || lPass == 2 ) {
    if ( lpTI -> Type != TT_AUDIO ) continue;
    if ( ( lPass == 1 ) != ( int )lpTI -> Default ) continue;
    lRes = _setup_audio_stream ( apCont, lpMyCont, t, lpTI );
    if ( lRes < 0 ) goto fail;
    if ( lRes > 0 ) lfHaveAudio = 1;
   } else {
    if ( lpTI -> Type != TT_SUB ) continue;
    if ( ( lPass == 3 ) != ( int )lpTI -> Default ) continue;
    lRes = _setup_sub_stream ( apCont, lpMyCont, t, lpTI );
    if ( lRes < 0 ) goto fail;
   }  /* end else */

  }  /* end for */

 }  /* end for */

 if ( !lfHaveVideo && !lfHaveAudio ) {
fail:
  mkv_Close ( lpMF );
  lpMyCont -> m_pMF = NULL;
  SMS_DestroyContainer ( apCont, 0 );
  lpFileCtx -> Seek ( lpFileCtx, 0 );
  return 0;
 }  /* end if */

 for ( t = 0; t < lnTracks; ++t ) {
  if ( lpMyCont -> m_TrackToStm[ t ] < 0 ) lpMyCont -> m_TrackMask |= ( 1ULL << t );
 }  /* end for */

 mkv_SetTrackMask ( lpMF, lpMyCont -> m_TrackMask );

 lpSeg = mkv_GetFileInfo ( lpMF );
 if ( lpSeg && lpSeg -> Duration > 0 ) lDuration = ( int64_t )( lpSeg -> Duration / 1000000ULL );

 if ( !lfHaveVideo ) SMSContainer_SetName ( apCont, lpFileCtx );

 apCont -> m_pName     = g_pMKV;
 apCont -> ReadPacket  = _ReadPacket;
 apCont -> Destroy     = _Destroy;
 apCont -> m_StartTime = 0;
 apCont -> m_Duration  = lDuration > 0 ? lDuration : 0x7FFFFFFFFFFFFFFFLL;

 if ( lfHaveVideo && lDuration > 0 ) {
  apCont -> Seek     = _Seek;
  apCont -> m_Flags |= SMS_CONT_FLAGS_SEEKABLE;
 }  /* end if */

 g_pSynthBuffer = lfMPEG12 ? SMS_SYNTH_BUFFER : SMS_AUD_SPR;

 return 1;

}  /* end SMS_GetContainerMKV */
