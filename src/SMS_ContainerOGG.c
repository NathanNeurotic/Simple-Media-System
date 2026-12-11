/*
#     ___  _ _      ___
#    |    | | |    |
# ___|    |   | ___|    PS2DEV Open Source Project.
#----------------------------------------------------------
# (c) 2007 Eugene Plotnikov <e-plotnikov@operamail.com>
# Licenced under Academic Free License version 2.0
# Review ps2sdk README & LICENSE files for further details.
#
*/
#include "SMS_ContainerOGG.h"
#include "SMS_FourCC.h"
#include "SMS_Locale.h"
#include "SMS_OGG.h"

#include <ctype.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#define OGM_STRM_INVALID -1
#define OGM_STRM_UNKNOWN  0
#define OGM_STRM_VORBIS   1
#define OGM_STRM_AUDIO    2
#define OGM_STRM_VIDEO    3
#define OGM_STRM_TEXT     4

#define OGM_SYNC_CHUNK    4096
#define OGM_PROBE_LIMIT   ( 256 * 1024 )
#define OGM_TAIL_SCAN     (  64 * 1024 )

#define MYCONT( c ) (  ( _OGMContainer* )( c ) -> m_pCtx               )
#define MYSTRM( s ) (  ( _OGMStream*    )( s ) -> m_pCtx               )

static const char s_pVorbis[] SMS_DATA_SECTION = "vorbis";
static const char s_pLang[]   SMS_DATA_SECTION = "LANGUAGE=";
static const char s_pVideo[]  SMS_DATA_SECTION = "video";
static const char s_pAudio[]  SMS_DATA_SECTION = "audio";
static const char s_pText[]   SMS_DATA_SECTION = "text";

typedef struct _OGMStream {

 ogg_stream_state m_StrmState;
 int              m_SerialNo;
 int              m_Type;
 int              m_HdrCount;
 int              m_GotComment;
 int              m_GotData;
 int              m_DefaultLen;
 int64_t          m_CurGranule;
 int64_t          m_LastPageGran;

} _OGMStream;

typedef struct _OGMContainer {

 ogg_sync_state m_SyncState;
 int            m_CurStm;

} _OGMContainer;

static int64_t _gcd ( int64_t aA, int64_t aB ) {

 while ( aB ) {
  int64_t lR = aA % aB;
  aA = aB;
  aB = lR;
 }  /* end while */

 return aA > 0 ? aA : 1;

}  /* end _gcd */

static int _parse_hex4 ( const char* apStr ) {

 int i, retVal = 0;

 for ( i = 0; i < 4; ++i ) {

  unsigned char lC = ( unsigned char )apStr[ i ];

  retVal <<= 4;

  if ( lC >= '0' && lC <= '9' )
   retVal |= lC - '0';
  else if ( lC >= 'a' && lC <= 'f' )
   retVal |= lC - 'a' + 10;
  else if ( lC >= 'A' && lC <= 'F' )
   retVal |= lC - 'A' + 10;
  else return -1;

 }  /* end for */

 return retVal;

}  /* end _parse_hex4 */

static int _ogg_next_page ( FileContext* apFileCtx, ogg_sync_state* apSync, ogg_page* apPage, int aMaxBytes ) {

 int lReadTotal = 0;

 while ( 1 ) {

  int lNP = ogg_sync_pageseek ( apSync, apPage );

  if ( lNP > 0 ) return 1;

  if ( lNP == 0 ) {

   char* lpBuf;
   int   lnRead;

   if (  FILE_EOF( apFileCtx ) || ( aMaxBytes > 0 && lReadTotal >= aMaxBytes )  ) return 0;

   lpBuf = ogg_sync_buffer ( apSync, OGM_SYNC_CHUNK );
   if ( !lpBuf ) return 0;

   lnRead = apFileCtx -> Read ( apFileCtx, lpBuf, OGM_SYNC_CHUNK );
   if ( lnRead <= 0 ) return 0;

   ogg_sync_wrote ( apSync, lnRead );
   lReadTotal += lnRead;

  }  /* end if */

 }  /* end while */

}  /* end _ogg_next_page */

static char* _parse_vorbis_lang ( const unsigned char* apData, int aLen ) {

 uint32_t lVendorLen, lNumComments, i;
 int      lPos = 7;

 if ( aLen < 11 || ( apData[ 0 ] & OGM_PACKET_TYPE_BITS ) != OGM_PACKET_TYPE_COMMENT ) return NULL;
 if (  memcmp ( &apData[ 1 ], s_pVorbis, 6 )  ) return NULL;

 memcpy ( &lVendorLen, &apData[ lPos ], 4 );
 lPos += 4;

 if ( lVendorLen > ( uint32_t )( aLen - lPos ) ) return NULL;
 lPos += ( int )lVendorLen;

 if ( aLen - lPos < 4 ) return NULL;
 memcpy ( &lNumComments, &apData[ lPos ], 4 );
 lPos += 4;

 for ( i = 0; i < lNumComments && aLen - lPos >= 4; ++i ) {

  uint32_t lComLen;

  memcpy ( &lComLen, &apData[ lPos ], 4 );
  lPos += 4;

  if ( lComLen > ( uint32_t )( aLen - lPos ) ) break;

  if (  lComLen > 9 && !strncmp ( ( const char* )&apData[ lPos ], s_pLang, 9 )  ) {

   uint32_t lValLen = lComLen - 9;
   char*    retVal  = ( char* )malloc ( lValLen + 1 );

   if ( retVal ) {
    memcpy ( retVal, &apData[ lPos + 9 ], lValLen );
    retVal[ lValLen ] = '\x00';
    while ( lValLen > 0 && ( retVal[ lValLen - 1 ] == ' ' || retVal[ lValLen - 1 ] == '\r' || retVal[ lValLen - 1 ] == '\n' ) )
     retVal[ --lValLen ] = '\x00';
   }  /* end if */

   return retVal;

  }  /* end if */

  lPos += ( int )lComLen;

 }  /* end for */

 return NULL;

}  /* end _parse_vorbis_lang */

static int _append_vorbis_hdr ( SMS_CodecContext* apCodecCtx, const unsigned char* apData, int aLen ) {

 int      lOldLen = apCodecCtx -> m_UserDataLen;
 int      lNewLen = lOldLen + 4 + aLen;
 uint8_t* lpBuf   = ( uint8_t* )realloc (  apCodecCtx -> m_pUserData, ( lNewLen + 15 ) & ~15  );
 uint32_t lSize   = ( uint32_t )aLen;

 if ( !lpBuf ) return 0;

 memcpy ( lpBuf + lOldLen,     &lSize, 4    );
 memcpy ( lpBuf + lOldLen + 4, apData, aLen );

 apCodecCtx -> m_pUserData   = lpBuf;
 apCodecCtx -> m_UserDataLen = ( short )lNewLen;

 return 1;

}  /* end _append_vorbis_hdr */

static int64_t _ogm_read_samples ( const unsigned char* apPkt, int aDefaultLen, int* apHdrLen ) {

 int     lHdrLen  = (  ( apPkt[ 0 ] & OGM_PACKET_LEN_BITS01 ) >> 6  ) |
                    (  ( apPkt[ 0 ] & OGM_PACKET_LEN_BITS2  ) << 1  );
 int64_t lnSamples = 0;
 int     i;

 for ( i = 0; i < lHdrLen; ++i )
  lnSamples = ( lnSamples << 8 ) | apPkt[ lHdrLen - i ];

 if ( lnSamples == 0 ) lnSamples = aDefaultLen > 0 ? aDefaultLen : 1;

 *apHdrLen = lHdrLen;

 return lnSamples;

}  /* end _ogm_read_samples */

static int _is_blank_sub ( const unsigned char* apData, int aLen ) {

 int i;

 for ( i = 0; i < aLen; ++i ) {

  unsigned char lC = apData[ i ];

  if ( lC == '\x00' ) break;
  if ( lC != ' ' && lC != '\t' && lC != '\r' && lC != '\n' ) return 0;

 }  /* end for */

 return 1;

}  /* end _is_blank_sub */

static SMS_Stream* _find_stream ( SMS_Container* apCont, int aSerial, int* apIdx ) {

 uint32_t i;

 for ( i = 0; i < apCont -> m_nStm; ++i ) {

  SMS_Stream* lpStm = apCont -> m_pStm[ i ];

  if ( lpStm && MYSTRM( lpStm ) -> m_SerialNo == aSerial ) {
   if ( apIdx ) *apIdx = ( int )i;
   return lpStm;
  }  /* end if */

 }  /* end for */

 return NULL;

}  /* end _find_stream */

static void _DestroyStream ( SMS_Stream* apStm ) {

 _OGMStream* lpMyStm = MYSTRM( apStm );

 if ( lpMyStm ) ogg_stream_clear ( &lpMyStm -> m_StrmState );

}  /* end _DestroyStream */

static void _Destroy ( SMS_Container* apCont, int afAll ) {

 _OGMContainer* lpMyCont = MYCONT( apCont );

 if ( lpMyCont ) ogg_sync_clear ( &lpMyCont -> m_SyncState );

 SMS_DestroyContainer ( apCont, afAll );

}  /* end _Destroy */

static void _reset_streams ( SMS_Container* apCont, int64_t aGranule ) {

 uint32_t i;

 for ( i = 0; i < apCont -> m_nStm; ++i ) {

  SMS_Stream* lpStm   = apCont -> m_pStm[ i ];
  _OGMStream* lpMyStm = MYSTRM( lpStm );

  ogg_stream_reset ( &lpMyStm -> m_StrmState );
  lpMyStm -> m_CurGranule   = aGranule;
  lpMyStm -> m_LastPageGran = aGranule;
  lpStm   -> m_CurDTS       = 0;

 }  /* end for */

}  /* end _reset_streams */

static int _stream_rem_packets ( ogg_stream_state* apSS ) {

 int i, lCount = 0;

 for ( i = apSS -> lacing_returned; i < apSS -> lacing_packet; ++i )
  if (  ( apSS -> lacing_vals[ i ] & 0xFF ) < 255  ) ++lCount;

 return lCount;

}  /* end _stream_rem_packets */

static int _ReadPacket ( SMS_Container* apCont, int* apIdx ) {

 _OGMContainer* lpMyCont  = MYCONT( apCont );
 FileContext*   lpFileCtx = apCont -> m_pFileCtx;
 uint32_t       lnStm     = apCont -> m_nStm;

 while ( 1 ) {

  uint32_t i;

  for ( i = 0; i < lnStm; ++i ) {

   uint32_t    lStmIdx = ( lpMyCont -> m_CurStm + i ) % lnStm;
   SMS_Stream* lpStm   = apCont -> m_pStm[ lStmIdx ];
   _OGMStream* lpMyStm = MYSTRM( lpStm );
   ogg_packet  lPacket;
   int         lRes;

   while (   (  lRes = _ogg_packetout ( &lpMyStm -> m_StrmState, &lPacket, 0 )  ) != 0   ) {

    if ( lRes < 0 ) {
     ogg_stream_packetout ( &lpMyStm -> m_StrmState, &lPacket );
     continue;
    }  /* end if */

    if ( !lpStm -> m_pPktBuf || lPacket.bytes <= 0 || ( lPacket.packet[ 0 ] & 1 ) != 0 ) {
     ogg_stream_packetout ( &lpMyStm -> m_StrmState, &lPacket );
     continue;
    }  /* end if */

    if ( lpMyStm -> m_Type == OGM_STRM_VORBIS ) {

     SMS_AVPacket* lpPkt;

     ogg_stream_packetout ( &lpMyStm -> m_StrmState, &lPacket );

     lpPkt = apCont -> AllocPacket ( lpStm -> m_pPktBuf, lPacket.bytes );
     if ( !lpPkt ) return -1;

     memcpy ( lpPkt -> m_pData, lPacket.packet, lPacket.bytes );
     lpPkt -> m_StmIdx  = lStmIdx;
     lpPkt -> m_Flags  |= SMS_PKT_FLAG_KEY;

     if ( lPacket.granulepos >= 0 ) {
      lpPkt -> m_PTS = lpPkt -> m_DTS = SMS_Rescale (
       lPacket.granulepos, SMS_TIME_BASE * ( int64_t )lpStm -> m_TimeBase.m_Num, lpStm -> m_TimeBase.m_Den
      );
      lpMyStm -> m_CurGranule = lPacket.granulepos;
     } else {
      lpPkt -> m_PTS = lpPkt -> m_DTS = SMS_NOPTS_VALUE;
     }  /* end else */

     lpMyCont -> m_CurStm = lStmIdx;
     *apIdx               = ( int )lStmIdx;

     return lPacket.bytes;

    } else {

     int                  lHdrLen;
     int64_t              lnSamples = _ogm_read_samples ( lPacket.packet, lpMyStm -> m_DefaultLen, &lHdrLen );
     int                  lPayLen   = lPacket.bytes - 1 - lHdrLen;
     const unsigned char* lpPayData = lPacket.packet + 1 + lHdrLen;
     SMS_AVPacket*        lpPkt;

     if ( lPayLen <= 0 ||
          ( lpMyStm -> m_Type == OGM_STRM_TEXT && _is_blank_sub ( lpPayData, lPayLen ) )
     ) {

      if ( lpMyStm -> m_Type == OGM_STRM_TEXT ) {
       int64_t lStart = lPacket.granulepos >= 0 ? lPacket.granulepos : lpMyStm -> m_CurGranule;
       if ( lStart >= 0 ) lpMyStm -> m_CurGranule = lStart + lnSamples;
      } else if ( lPacket.granulepos >= 0 ) {
       lpMyStm -> m_CurGranule = lPacket.granulepos;
      } else if ( lpMyStm -> m_CurGranule >= 0 ) {
       lpMyStm -> m_CurGranule += lnSamples;
      }  /* end else */

      ogg_stream_packetout ( &lpMyStm -> m_StrmState, &lPacket );
      continue;

     }  /* end if */

     ogg_stream_packetout ( &lpMyStm -> m_StrmState, &lPacket );

     lpPkt = apCont -> AllocPacket ( lpStm -> m_pPktBuf, lPayLen );
     if ( !lpPkt ) return -1;

     memcpy ( lpPkt -> m_pData, lpPayData, lPayLen );
     lpPkt -> m_StmIdx = lStmIdx;

     if ( lpMyStm -> m_Type == OGM_STRM_TEXT ) {

      int64_t lStart = lPacket.granulepos >= 0 ? lPacket.granulepos : lpMyStm -> m_CurGranule;

      if ( lStart < 0 ) lStart = 0;

      lpPkt -> m_Flags   |= SMS_PKT_FLAG_SUB;
      lpPkt -> m_PTS      = SMS_Rescale ( lStart,    SMS_TIME_BASE * ( int64_t )lpStm -> m_TimeBase.m_Num, lpStm -> m_TimeBase.m_Den );
      lpPkt -> m_Duration = ( int32_t )SMS_Rescale ( lnSamples, SMS_TIME_BASE * ( int64_t )lpStm -> m_TimeBase.m_Num, lpStm -> m_TimeBase.m_Den );

      lpMyStm -> m_CurGranule = lStart + lnSamples;

     } else {

      if ( lpMyStm -> m_Type != OGM_STRM_VIDEO || ( lPacket.packet[ 0 ] & OGM_PACKET_IS_SYNCPOINT ) )
       lpPkt -> m_Flags |= SMS_PKT_FLAG_KEY;

      lpPkt -> m_DTS = lpMyStm -> m_CurGranule >= 0 ? lpMyStm -> m_CurGranule : SMS_NOPTS_VALUE;
      lpPkt -> m_PTS = SMS_NOPTS_VALUE;

      if ( lpPkt -> m_DTS != SMS_NOPTS_VALUE )
       SMSContainer_CalcPktFields ( lpStm, lpPkt );

      if ( lPacket.granulepos >= 0 )
       lpMyStm -> m_CurGranule = lPacket.granulepos;
      else if ( lpMyStm -> m_CurGranule >= 0 )
       lpMyStm -> m_CurGranule += lnSamples;

     }  /* end else */

     lpMyCont -> m_CurStm = lStmIdx;
     *apIdx               = ( int )lStmIdx;

     return lPayLen;

    }  /* end else */

   }  /* end while */

  }  /* end for */

  {  /* begin block: read next page */

   ogg_page lPage;

   if (  !_ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, &lPage, 0 )  ) break;

   {
    int         lIdx  = 0;
    SMS_Stream* lpStm = _find_stream (  apCont, ogg_page_serialno ( &lPage ), &lIdx  );

    if ( lpStm && lpStm -> m_pPktBuf ) {
     ogg_stream_pagein ( &MYSTRM( lpStm ) -> m_StrmState, &lPage );
     MYSTRM( lpStm ) -> m_LastPageGran = ogg_page_granulepos ( &lPage );
     lpMyCont -> m_CurStm              = lIdx;
    }  /* end if */
   }

  }  /* end block */

 }  /* end while */

 return -1;

}  /* end _ReadPacket */

static int _Seek ( SMS_Container* apCont, int anIdx, int aDir, uint32_t aPos ) {

 _OGMContainer* lpMyCont;
 FileContext*   lpFileCtx;
 SMS_Stream*    lpVideoStm;
 _OGMStream*    lpVideoMyStm;
 int64_t        lTarget, lTargetMS;
 uint32_t       lLow, lHigh, lTryPos;
 int            lIter, lBackRetry;
 ogg_page       lPage;

 if (  !apCont || anIdx < 0 || anIdx >= ( int )apCont -> m_nStm || !apCont -> m_pCtx  ) return 0;

 lpMyCont     = MYCONT( apCont );
 lpFileCtx    = apCont -> m_pFileCtx;
 lpVideoStm   = apCont -> m_pStm[ anIdx ];
 lpVideoMyStm = MYSTRM( lpVideoStm );

 if ( lpVideoMyStm -> m_Type != OGM_STRM_VIDEO ) return 0;

 aDir      = aDir > 0 ? 1 : -1;
 lTarget   = ( int64_t )aPos;
 lTargetMS = SMS_Rescale ( lTarget, SMS_TIME_BASE * ( int64_t )lpVideoStm -> m_TimeBase.m_Num, lpVideoStm -> m_TimeBase.m_Den );

 if ( lTarget <= 0 ) {
  lpFileCtx -> Seek ( lpFileCtx, 0 );
  ogg_sync_reset ( &lpMyCont -> m_SyncState );
  _reset_streams ( apCont, 0 );
  lpMyCont -> m_CurStm = anIdx;
  return 1;
 }  /* end if */

 if ( lTargetMS >= apCont -> m_Duration ) {
  if ( aDir > 0 ) return 0;
  lTarget = SMS_Rescale (
   apCont -> m_Duration > 3000 ? apCont -> m_Duration - 3000 : 0,
   lpVideoStm -> m_TimeBase.m_Den,
   SMS_TIME_BASE * ( int64_t )lpVideoStm -> m_TimeBase.m_Num
  );
 }  /* end if */

 lLow  = 0;
 lHigh = lpFileCtx -> m_Size;

 for ( lIter = 0; lIter < 12 && lHigh - lLow > 65536; ++lIter ) {

  uint32_t lMid     = lLow + (  ( lHigh - lLow ) >> 1  );
  int64_t  lGran    = -1;
  uint32_t lPagePos = lMid;

  lpFileCtx -> Seek ( lpFileCtx, lMid );
  ogg_sync_reset ( &lpMyCont -> m_SyncState );

  while (  _ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, &lPage, 262144 )  ) {

   if (  ogg_page_serialno ( &lPage ) == lpVideoMyStm -> m_SerialNo  ) {

    s64 lG = ogg_page_granulepos ( &lPage );

    if ( lG >= 0 ) {
     uint32_t lTail = ( uint32_t )( lpMyCont -> m_SyncState.fill - lpMyCont -> m_SyncState.returned ) +
                      ( uint32_t )lPage.header_len + ( uint32_t )lPage.body_len;
     lGran    = lG;
     lPagePos = lpFileCtx -> m_CurPos >= lTail ? lpFileCtx -> m_CurPos - lTail : lMid;
     break;
    }  /* end if */

   }  /* end if */

  }  /* end while */

  if ( lGran < 0 ) {
   lHigh = lMid;
  } else if ( lGran < lTarget ) {
   if ( lPagePos <= lLow ) break;
   lLow = lPagePos;
  } else {
   lHigh = lMid;
  }  /* end else */

 }  /* end for */

 lTryPos = lLow;

 for ( lBackRetry = 0; lBackRetry < 6; ++lBackRetry ) {

  int64_t lFirstKFGran = -1;

  lpFileCtx -> Seek ( lpFileCtx, lTryPos );
  ogg_sync_reset ( &lpMyCont -> m_SyncState );
  _reset_streams ( apCont, -1 );

  while (  _ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, &lPage, 0 )  ) {

   if (  ogg_page_serialno ( &lPage ) == lpVideoMyStm -> m_SerialNo  ) {

    s64        lPageGran = ogg_page_granulepos ( &lPage );
    ogg_packet lPkt;
    int        lRes;

    ogg_stream_pagein ( &lpVideoMyStm -> m_StrmState, &lPage );
    if ( lPageGran >= 0 ) lpVideoMyStm -> m_LastPageGran = lPageGran;

    while (   (  lRes = _ogg_packetout ( &lpVideoMyStm -> m_StrmState, &lPkt, 0 )  ) != 0   ) {

     int     lnRem;
     int64_t lEstGran;

     if ( lRes < 0 ) {
      ogg_stream_packetout ( &lpVideoMyStm -> m_StrmState, &lPkt );
      continue;
     }  /* end if */

     if ( lPkt.bytes <= 0 || ( lPkt.packet[ 0 ] & 1 ) != 0 ) {
      ogg_stream_packetout ( &lpVideoMyStm -> m_StrmState, &lPkt );
      continue;
     }  /* end if */

     lnRem    = _stream_rem_packets ( &lpVideoMyStm -> m_StrmState );
     lEstGran = lPageGran >= 0 ? ( lPageGran - lnRem ) : 0;
     if ( lEstGran < 0 ) lEstGran = 0;

     if ( lPkt.packet[ 0 ] & OGM_PACKET_IS_SYNCPOINT ) {

      if ( lFirstKFGran < 0 ) lFirstKFGran = lEstGran;

      if ( aDir > 0 ) {

       if ( lEstGran >= lTarget ) {
        lpVideoMyStm -> m_CurGranule = lEstGran;
        lpVideoStm   -> m_CurDTS     = lEstGran;
        lpMyCont     -> m_CurStm     = anIdx;
        return 1;
       }  /* end if */

      } else {

       if ( lEstGran <= lTarget || lTryPos == 0 ) {
        lpVideoMyStm -> m_CurGranule = lEstGran;
        lpVideoStm   -> m_CurDTS     = lEstGran;
        lpMyCont     -> m_CurStm     = anIdx;
        return 1;
       }  /* end if */

       /* Landed past lTarget while rewinding: step back and retry. */
       goto step_back;

      }  /* end else */

     }  /* end if */

     ogg_stream_packetout ( &lpVideoMyStm -> m_StrmState, &lPkt );

    }  /* end while */

   }  /* end if */

  }  /* end while */

  if ( aDir > 0 || lTryPos == 0 ) break;
step_back:
  lTryPos = lTryPos > ( 512 * 1024 ) ? lTryPos - ( 512 * 1024 ) : 0;

 }  /* end for */

 return 0;

}  /* end _Seek */

static int _probe_ogm_bos ( SMS_Container* apCont, ogg_page* apPage, int* apTotalStreams ) {

 FileContext*   lpFileCtx = apCont -> m_pFileCtx;
 _OGMContainer* lpMyCont  = MYCONT( apCont );
 int            lTotal    = 0;
 int            lHasPage;

 if (  !_ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, apPage, 65536 )  ) return 0;
 if (  !ogg_page_bos ( apPage )  ) return 0;

 do {

  int              lSerial = ogg_page_serialno ( apPage );
  ogg_stream_state lTmpSS;
  ogg_packet       lPacket;

  ++lTotal;

  if ( apCont -> m_nStm >= SMS_MAX_STREAMS - 1 ) {
   lHasPage = _ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, apPage, 65536 );
   continue;
  }  /* end if */

  ogg_stream_init ( &lTmpSS, lSerial );

  if ( ogg_stream_pagein ( &lTmpSS, apPage ) == 0 &&
       ogg_stream_packetout ( &lTmpSS, &lPacket ) == 1
  ) {

   SMS_Stream*       lpStm      = ( SMS_Stream* )calloc (  1, sizeof ( SMS_Stream ) + sizeof ( _OGMStream )  );
   SMS_CodecContext* lpCodecCtx = lpStm ? ( SMS_CodecContext* )calloc (  1, sizeof ( SMS_CodecContext )  ) : NULL;
   _OGMStream*       lpMyStm;

   if ( !lpStm || !lpCodecCtx ) {
    if ( lpStm ) free ( lpStm );
    ogg_stream_clear ( &lTmpSS );
    return 0;
   }  /* end if */

   lpMyStm = ( _OGMStream* )(  ( char* )lpStm + sizeof ( SMS_Stream )  );
   lpStm -> m_pCodec           = lpCodecCtx;
   lpStm -> m_pCtx             = lpMyStm;
   lpStm -> m_ID               = ( uint32_t )lSerial;
   lpStm -> Destroy            = _DestroyStream;
   lpCodecCtx -> m_Type        = SMS_CodecTypeUnknown;

   lpMyStm -> m_SerialNo       = lSerial;
   lpMyStm -> m_Type           = OGM_STRM_UNKNOWN;
   lpMyStm -> m_DefaultLen     = 1;
   lpMyStm -> m_StrmState      = lTmpSS;

   apCont -> m_pStm[ apCont -> m_nStm++ ] = lpStm;

   if ( lPacket.bytes >= 7 && lPacket.packet[ 0 ] == 0x01 && !memcmp ( &lPacket.packet[ 1 ], s_pVorbis, 6 ) ) {

    vorbis_info    lInfo;
    vorbis_comment lComment;

    vorbis_info_init    ( &lInfo    );
    vorbis_comment_init ( &lComment );

    if ( vorbis_synthesis_headerin ( &lInfo, &lComment, &lPacket ) == 0 &&
         lInfo.channels >= 1 && lInfo.channels <= 2 && lInfo.rate > 0
    ) {

     lpMyStm -> m_Type           = OGM_STRM_VORBIS;
     lpMyStm -> m_HdrCount       = 1;
     lpStm   -> m_Flags         |= SMS_STRM_FLAGS_AUDIO;
     lpStm   -> m_SampleRate     = lInfo.rate;

     lpCodecCtx -> m_Type          = SMS_CodecTypeAudio;
     lpCodecCtx -> m_Tag           = 0x0000674F;
     lpCodecCtx -> m_ID            = SMS_CodecID_OGGV;
     lpCodecCtx -> m_Channels      = lInfo.channels;
     lpCodecCtx -> m_SampleRate    = lInfo.rate;
     lpCodecCtx -> m_BitsPerSample = 16;
     lpCodecCtx -> m_BitRate       = lInfo.bitrate_nominal > 0 ? lInfo.bitrate_nominal : ( lInfo.channels * lInfo.rate * 16 );

     SMSContainer_SetPTSInfo ( lpStm, 1, lInfo.rate );
     _append_vorbis_hdr ( lpCodecCtx, lPacket.packet, lPacket.bytes );

    } else lpMyStm -> m_Type = OGM_STRM_INVALID;

    vorbis_comment_clear ( &lComment );
    vorbis_info_clear    ( &lInfo    );

   } else if (  ( lPacket.packet[ 0 ] & OGM_PACKET_TYPE_BITS ) == OGM_PACKET_TYPE_HEADER &&
                lPacket.bytes >= ( int )sizeof ( ogg_stream_header ) + 1
   ) {

    ogg_stream_header lHdr;

    memcpy ( &lHdr, &lPacket.packet[ 1 ], sizeof ( ogg_stream_header ) );
    lpMyStm -> m_HdrCount   = 1;
    lpMyStm -> m_DefaultLen = lHdr.default_len > 0 ? lHdr.default_len : 1;

    if (  !strncmp ( lHdr.streamtype, s_pVideo, 5 )  ) {

     int64_t lNum = 10000000LL * ( lHdr.samples_per_unit > 0 ? lHdr.samples_per_unit : 1 );
     int64_t lDen = lHdr.time_unit > 0 ? lHdr.time_unit : 400000LL;
     int64_t lG   = _gcd ( lNum, lDen );

     lNum /= lG;
     lDen /= lG;
     while (  ( lNum | lDen ) > 0x7FFFFFFFLL  ) {
      lNum >>= 1;
      lDen >>= 1;
     }  /* end while */
     if ( lNum <= 0 ) lNum = 25;
     if ( lDen <= 0 ) lDen =  1;

     lpMyStm -> m_Type = OGM_STRM_VIDEO;
     lpStm   -> m_Flags |= SMS_STRM_FLAGS_VIDEO;

     lpCodecCtx -> m_Tag           = SMS_GetFourCC ( lHdr.subtype );
     lpCodecCtx -> m_ID            = SMS_CodecGetID ( SMS_CodecTypeVideo, lpCodecCtx -> m_Tag );
     lpCodecCtx -> m_Type          = lpCodecCtx -> m_ID != SMS_CodecID_NULL ? SMS_CodecTypeVideo : SMS_CodecTypeUnknown;
     lpCodecCtx -> m_Width         = lHdr.sh.video.width;
     lpCodecCtx -> m_Height        = lHdr.sh.video.height;
     lpCodecCtx -> m_FrameRate     = ( uint32_t )lNum;
     lpCodecCtx -> m_FrameRateBase = ( uint32_t )lDen;
     lpStm      -> m_RealFrameRate     = ( uint32_t )lNum;
     lpStm      -> m_RealFrameRateBase = ( uint32_t )lDen;

     SMSContainer_SetPTSInfo ( lpStm, ( int )lDen, ( int )lNum );

    } else if (  !strncmp ( lHdr.streamtype, s_pAudio, 5 )  ) {

     int64_t lSR  = lHdr.time_unit > 0 ? ( 10000000LL * lHdr.samples_per_unit ) / lHdr.time_unit : 48000;

     if ( lSR <= 0 ) lSR = 48000;

     lpMyStm -> m_Type       = OGM_STRM_AUDIO;
     lpStm   -> m_Flags     |= SMS_STRM_FLAGS_AUDIO;
     lpStm   -> m_SampleRate = ( int32_t )lSR;

     lpCodecCtx -> m_Tag           = SMS_GetFourCC ( lHdr.subtype );
     lpCodecCtx -> m_ID            = SMS_CodecGetID ( SMS_CodecTypeAudio, lpCodecCtx -> m_Tag );
     if ( !lpCodecCtx -> m_ID ) {
      lpCodecCtx -> m_Tag          = _parse_hex4 ( lHdr.subtype );
      lpCodecCtx -> m_ID           = lpCodecCtx -> m_Tag > 0 ? SMS_CodecGetID ( SMS_CodecTypeAudio, lpCodecCtx -> m_Tag ) : SMS_CodecID_NULL;
     }
     lpCodecCtx -> m_Type          = lpCodecCtx -> m_ID != SMS_CodecID_NULL ? SMS_CodecTypeAudio : SMS_CodecTypeUnknown;
     lpCodecCtx -> m_Channels      = lHdr.sh.audio.channels > 0 ? lHdr.sh.audio.channels : 2;
     lpCodecCtx -> m_BlockAlign    = lHdr.sh.audio.blockalign;
     lpCodecCtx -> m_BitsPerSample = lHdr.bits_per_sample ? lHdr.bits_per_sample : 16;
     lpCodecCtx -> m_SampleRate    = ( int32_t )lSR;
     lpCodecCtx -> m_BitRate       = lHdr.sh.audio.avgbytespersec > 0 ? lHdr.sh.audio.avgbytespersec * 8
                                                                      : ( int32_t )( lSR * lpCodecCtx -> m_Channels * 16 );

     SMSContainer_SetPTSInfo ( lpStm, 1, ( int )lSR );

    } else if (  !strncmp ( lHdr.streamtype, s_pText, 4 )  ) {

     int64_t lUnit = lHdr.time_unit > 0 ? ( 10000000LL * lHdr.samples_per_unit ) / lHdr.time_unit : 1000;

     if ( lUnit <= 0 ) lUnit = 1000;

     lpMyStm -> m_Type = OGM_STRM_TEXT;
     lpStm   -> m_Flags |= SMS_STRM_FLAGS_SUBTL;

     lpCodecCtx -> m_Type = SMS_CodecTypeUnknown;
     lpCodecCtx -> m_ID   = SMS_CodecID_SUBRIP;
     lpCodecCtx -> m_Tag  = SMS_MKTAG( 'S', 'R', 'T', ' ' );

     SMSContainer_SetPTSInfo ( lpStm, 1, ( int )lUnit );

    }  /* end if */

   } else {

    lpMyStm -> m_Type = OGM_STRM_INVALID;

   }  /* end else */

  } else {
   ogg_stream_clear ( &lTmpSS );
  }  /* end else */

  lHasPage = _ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, apPage, 65536 );

 } while ( lHasPage && ogg_page_bos ( apPage ) );

 *apTotalStreams = lTotal;

 return apCont -> m_nStm > 0;

}  /* end _probe_ogm_bos */

static void _probe_ogm_headers ( SMS_Container* apCont, ogg_page* apPage, int afHavePage ) {

 FileContext*   lpFileCtx = apCont -> m_pFileCtx;
 _OGMContainer* lpMyCont  = MYCONT( apCont );
 int            lBytes    = 0;

 while ( afHavePage || ( lBytes < OGM_PROBE_LIMIT && _ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, apPage, OGM_PROBE_LIMIT - lBytes ) ) ) {

  SMS_Stream* lpStm = _find_stream (  apCont, ogg_page_serialno ( apPage ), NULL  );
  uint32_t    i;
  int         lfDone = 1;

  if ( !afHavePage ) lBytes += apPage -> header_len + apPage -> body_len;
  afHavePage = 0;

  if ( lpStm ) {

   _OGMStream* lpMyStm = MYSTRM( lpStm );
   ogg_packet  lPacket;

   ogg_stream_pagein ( &lpMyStm -> m_StrmState, apPage );

   while ( ogg_stream_packetout ( &lpMyStm -> m_StrmState, &lPacket ) == 1 ) {

    if ( lpMyStm -> m_Type == OGM_STRM_VORBIS && lpMyStm -> m_HdrCount < 3 && ( lPacket.packet[ 0 ] & 1 ) != 0 ) {

     if ( lPacket.packet[ 0 ] == OGM_PACKET_TYPE_COMMENT && !lpStm -> m_pName )
      lpStm -> m_pName = _parse_vorbis_lang ( lPacket.packet, lPacket.bytes );

     _append_vorbis_hdr ( lpStm -> m_pCodec, lPacket.packet, lPacket.bytes );
     ++lpMyStm -> m_HdrCount;

    } else if ( ( lPacket.packet[ 0 ] & OGM_PACKET_TYPE_BITS ) == OGM_PACKET_TYPE_COMMENT ) {

     if ( !lpStm -> m_pName )
      lpStm -> m_pName = _parse_vorbis_lang ( lPacket.packet, lPacket.bytes );
     lpMyStm -> m_GotComment = 1;

    } else if ( ( lPacket.packet[ 0 ] & 1 ) == 0 ) {

     lpMyStm -> m_GotData = 1;

    }  /* end else */

   }  /* end while */

  }  /* end if */

  for ( i = 0; i < apCont -> m_nStm; ++i ) {

   _OGMStream* lpS = MYSTRM( apCont -> m_pStm[ i ] );

   if ( lpS -> m_Type == OGM_STRM_VORBIS ) {
    if ( lpS -> m_HdrCount < 3 ) { lfDone = 0; break; }
   } else if ( lpS -> m_Type == OGM_STRM_VIDEO || lpS -> m_Type == OGM_STRM_AUDIO || lpS -> m_Type == OGM_STRM_TEXT ) {
    if ( !lpS -> m_GotComment && !lpS -> m_GotData ) { lfDone = 0; break; }
   }  /* end if */

  }  /* end for */

  if ( lfDone ) break;

 }  /* end while */

}  /* end _probe_ogm_headers */

static int64_t _probe_ogm_duration ( SMS_Container* apCont ) {

 FileContext*   lpFileCtx = apCont -> m_pFileCtx;
 _OGMContainer* lpMyCont  = MYCONT( apCont );
 uint32_t       lStart    = lpFileCtx -> m_Size > OGM_TAIL_SCAN ? lpFileCtx -> m_Size - OGM_TAIL_SCAN : 0;
 int64_t        lMaxMS    = 0;
 ogg_page       lPage;

 lpFileCtx -> Seek ( lpFileCtx, lStart );
 ogg_sync_reset ( &lpMyCont -> m_SyncState );

 while (  _ogg_next_page ( lpFileCtx, &lpMyCont -> m_SyncState, &lPage, 0 )  ) {

  SMS_Stream* lpStm = _find_stream (  apCont, ogg_page_serialno ( &lPage ), NULL  );

  if ( lpStm ) {

   _OGMStream* lpMyStm = MYSTRM( lpStm );
   s64         lGran   = ogg_page_granulepos ( &lPage );

   if ( lGran > 0 && ( lpMyStm -> m_Type == OGM_STRM_VIDEO || lpMyStm -> m_Type == OGM_STRM_VORBIS || lpMyStm -> m_Type == OGM_STRM_AUDIO ) ) {

    int64_t lMS = SMS_Rescale ( lGran, SMS_TIME_BASE * ( int64_t )lpStm -> m_TimeBase.m_Num, lpStm -> m_TimeBase.m_Den );

    if ( lMS > lpStm -> m_Duration ) lpStm -> m_Duration = lMS;
    if ( lMS > lMaxMS              ) lMaxMS = lMS;

   }  /* end if */

  }  /* end if */

 }  /* end while */

 return lMaxMS;

}  /* end _probe_ogm_duration */

uint64_t SMS_OGGVProbe ( FileContext* apFileCtx, SMS_AudioInfo* apInfo ) {

 uint64_t         retVal = 0;
 char*            lpBuf;
 unsigned int     lnRead;
 ogg_sync_state   lSyncState;
 ogg_stream_state lStrmState;
 ogg_page         lPage;
 ogg_packet       lPacket;
 vorbis_info      lInfo;
 vorbis_comment   lComment;

 ogg_sync_init ( &lSyncState );
 lpBuf  = ogg_sync_buffer ( &lSyncState, 4096 );
 lnRead = apFileCtx -> Read ( apFileCtx, lpBuf, 4096 );
 ogg_sync_wrote ( &lSyncState, lnRead );

 if (  ogg_sync_pageout ( &lSyncState, &lPage ) == 1  ) {

  ogg_stream_init (  &lStrmState, ogg_page_serialno ( &lPage )  );
  vorbis_info_init    ( &lInfo    );
  vorbis_comment_init ( &lComment );

  if (  ogg_stream_pagein         ( &lStrmState, &lPage         ) == 0 &&
        ogg_stream_packetout      ( &lStrmState, &lPacket       ) == 1 &&
        vorbis_synthesis_headerin ( &lInfo, &lComment, &lPacket ) == 0
  ) {
   int i = 0;
   while ( i < 2 ) {
    while ( i < 2 ) {
     int lRes = ogg_sync_pageout ( &lSyncState, &lPage );
     if ( lRes == 0 ) break;
     if ( lRes == 1 ) {
      ogg_stream_pagein ( &lStrmState, &lPage );
      while ( i < 2 ) {
       lRes = ogg_stream_packetout ( &lStrmState, &lPacket );
       if ( lRes == 0 ) break;
       if ( lRes  < 0 ) goto end;
       vorbis_synthesis_headerin ( &lInfo, &lComment, &lPacket );
       ++i;
      }  /* end while */
     }  /* end if */
    }  /* end while */
    lpBuf  = ogg_sync_buffer ( &lSyncState, 4096 );
    lnRead = apFileCtx -> Read ( apFileCtx, lpBuf, 4096 );
    if ( lnRead == 0 && i < 2 ) goto end;
    ogg_sync_wrote ( &lSyncState, lnRead );
   }  /* end while */

   apInfo -> m_SampleRate = lInfo.rate;
   apInfo -> m_nChannels  = lInfo.channels;
   apInfo -> m_BitRate    = lInfo.bitrate_nominal;

   retVal = lInfo.channels < 3 ? 1 : -1;

  }  /* end if */
end:
  ogg_stream_clear ( &lStrmState );
  vorbis_comment_clear ( &lComment );
  vorbis_info_clear    ( &lInfo    );

 }  /* end if */

 ogg_sync_clear ( &lSyncState );

 apFileCtx -> Seek ( apFileCtx, 0 );

 return retVal;

}  /* end SMS_OGGVProbe */

static int _setup_ogg_vorbis ( SMS_Container* apCont ) {

 int           retVal    = 0;
 FileContext*  lpFileCtx = apCont -> m_pFileCtx;
 SMS_AudioInfo lInfo;

 if (   (  retVal = ( int )SMS_OGGVProbe ( lpFileCtx, &lInfo  )  ) > 0   ) {

  SMS_Stream*       lpStm;
  SMS_CodecContext* lpCodecCtx;

  apCont -> m_DefPackSize = 4096;
  apCont -> m_DefPackIdx  = 0;
  apCont -> m_pName       = g_pOGGStr;
  apCont -> ReadPacket    = SMSContainer_DefReadPacket;
  apCont -> m_pStm[ 0 ]   = lpStm = ( SMS_Stream* )calloc (  1, sizeof ( SMS_Stream )  );
  apCont -> m_nStm        = 1;

  lpStm -> m_pCodec     = lpCodecCtx = ( SMS_CodecContext* )calloc (  1, sizeof ( SMS_CodecContext )  );
  lpStm -> m_Flags     |= SMS_STRM_FLAGS_AUDIO;
  lpStm -> m_SampleRate = lInfo.m_SampleRate;

  lpCodecCtx -> m_Type          = SMS_CodecTypeAudio;
  lpCodecCtx -> m_Tag           = 0x0000674F;
  lpCodecCtx -> m_ID            = SMS_CodecID_OGGV;
  lpCodecCtx -> m_Channels      = lInfo.m_nChannels;
  lpCodecCtx -> m_SampleRate    = lInfo.m_SampleRate;
  lpCodecCtx -> m_BitsPerSample = 16;
  lpCodecCtx -> m_BitRate       = lInfo.m_BitRate;

  retVal = SMSContainer_SetName ( apCont, lpFileCtx );

 }  /* end if */

 lpFileCtx -> Seek ( lpFileCtx, 0 );

 return retVal;

}  /* end _setup_ogg_vorbis */

int SMS_GetContainerOGG ( SMS_Container* apCont ) {

 int            retVal = 0;
 FileContext*   lpFileCtx = apCont -> m_pFileCtx;
 _OGMContainer* lpMyCont;
 ogg_page       lPage;
 int            lTotalStreams = 0;
 int            lHavePage;
 uint32_t       i;
 int64_t        lDuration;

 if (  ( int )lpFileCtx <= 0  ) return retVal;

 lpMyCont = ( _OGMContainer* )calloc (  1, sizeof ( _OGMContainer )  );
 if ( !lpMyCont ) return retVal;

 ogg_sync_init ( &lpMyCont -> m_SyncState );
 apCont -> m_pCtx = lpMyCont;

 if (  !_probe_ogm_bos ( apCont, &lPage, &lTotalStreams )  ) {
  ogg_sync_clear ( &lpMyCont -> m_SyncState );
  SMS_DestroyContainer ( apCont, 0 );
  lpFileCtx -> Seek ( lpFileCtx, 0 );
  return retVal;
 }  /* end if */

 /* Single-stream Vorbis OGG keeps the raw packet reader expected by M3U. */
 if ( apCont -> m_nStm == 1 && lTotalStreams == 1 &&
      MYSTRM( apCont -> m_pStm[ 0 ] ) -> m_Type == OGM_STRM_VORBIS
 ) {
  ogg_sync_clear ( &lpMyCont -> m_SyncState );
  SMS_DestroyContainer ( apCont, 0 );
  lpFileCtx -> Seek ( lpFileCtx, 0 );
  return _setup_ogg_vorbis ( apCont );
 }  /* end if */

 lHavePage = !ogg_page_bos ( &lPage );
 _probe_ogm_headers ( apCont, &lPage, lHavePage );

 for ( i = 0; i < apCont -> m_nStm; ++i ) {

  SMS_Stream* lpStm   = apCont -> m_pStm[ i ];
  _OGMStream* lpMyStm = MYSTRM( lpStm );

  if ( lpMyStm -> m_Type == OGM_STRM_VORBIS ) {
   if ( lpMyStm -> m_HdrCount < 3 )
    lpStm -> m_pCodec -> m_ID = SMS_CodecID_NULL;
   else retVal = 1;
  } else if ( lpMyStm -> m_Type == OGM_STRM_VIDEO || lpMyStm -> m_Type == OGM_STRM_AUDIO ) {
   if ( lpStm -> m_pCodec -> m_ID != SMS_CodecID_NULL ) retVal = 1;
  }  /* end if */

 }  /* end for */

 if ( !retVal ) {
  ogg_sync_clear ( &lpMyCont -> m_SyncState );
  SMS_DestroyContainer ( apCont, 0 );
  lpFileCtx -> Seek ( lpFileCtx, 0 );
  return retVal;
 }  /* end if */

 lDuration = _probe_ogm_duration ( apCont );

 lpFileCtx -> Seek ( lpFileCtx, 0 );
 ogg_sync_reset ( &lpMyCont -> m_SyncState );
 _reset_streams ( apCont, 0 );

 apCont -> m_pName     = g_pOGMStr;
 apCont -> ReadPacket  = _ReadPacket;
 apCont -> Destroy     = _Destroy;
 apCont -> m_StartTime = 0;

 if ( lDuration > 0 ) {
  apCont -> m_Duration = lDuration;
  apCont -> m_Flags   |= SMS_CONT_FLAGS_RESUMABLE;
  apCont -> Seek       = _Seek;
 } else {
  apCont -> m_Duration = 0x7FFFFFFFFFFFFFFFLL;
 }  /* end else */

 return retVal;

}  /* end SMS_GetContainerOGG */
