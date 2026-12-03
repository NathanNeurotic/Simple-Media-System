/*
#     ___  _ _      ___
#    |    | | |    |
# ___|    |   | ___|    PS2DEV Open Source Project.
#----------------------------------------------------------
# (c) 2005-2006 Eugene Plotnikov <e-plotnikov@operamail.com>
# (c) 2005 USB support by weltall
# (c) 2005 HOST support by Ronald Andersson (AKA: dlanor)
# Licenced under Academic Free License version 2.0
# Review ps2sdk README & LICENSE files for further details.
#
*/
#include "SMS.h"
#include "SMS_FileDir.h"
#include "SMS_GUIcons.h"
#include "SMS_GUI.h"
#include "SMS_Locale.h"
#include "SMS_Config.h"
#include "SMS_CDVD.h"
#include "SMS_CDDA.h"
#include "SMS_FileContext.h"
#include "SMS_Sounds.h"
#include "SMS_IOP.h"
#include "SMS_SMB.h"
#include "SMS_Container.h"
#include "SMS_ContainerM3U.h"

#include <kernel.h>
#include <string.h>
#include <fileio.h>
#include <fileXio_rpc.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <malloc.h>

/* Reuse exactly the SMB profile selected by the login path. */
extern SMBLoginInfo* _lookup_login_info ( void );

char g_pUSB   [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "mass0";  /* [4]=digit placeholder: keeps the NUL at [5] the array's own, not a neighbour's */
char g_pCDROM [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "cdfs";
char g_pHDD0  [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "hdd0";
char g_pCDDA  [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "cdda";
char g_pHOST  [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "host";
char g_pDVD   [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "cdfs";
char g_pCDDAFS[] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "cddafs:/";
char g_pSMB   [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "smb";
char g_pSMBS  [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "smb:";
char g_pMMCE  [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "mmce0";  /* [4]=digit placeholder ( mirrors SMS_IOP.c lMmce[]="mmceX:" ); was "mmce" -> the g_CMedia==7 digit write ate the terminator and ran into s_pAVI (".avi") */
char g_pUDPFS [] __attribute__(   (  aligned( 4 ), section( ".data" )  )   ) = "udpfs";  /* UDPFS network drive: a single iomanX device, so NO unit digit ( unlike mmce0/mmce1 ) */

static char s_pAVI [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".avi";
static char s_pDIVX[] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".divx";
static char s_pXVID[] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".xvid";
static char s_pMPG [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".mpg";
static char s_pMPEG[] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".mpeg";
static char s_pMP3 [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".mp3";
static char s_pM3U [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".m3u";
static char s_pMPA [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".mpa";
static char s_pMP2 [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".mp2";
static char s_pOGG [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".ogg";
static char s_pOGM [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".ogm";
static char s_pWMA [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".wma";
static char s_pM4A [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".m4a";
static char s_pAAC [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".aac";
static char s_pMP4 [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".mp4";
static char s_pMKV [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".mkv";
static char s_pFLAC[] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".flac";
static char s_pAC3 [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".ac3";
static char s_pJPG [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".jpg";
static char s_pJPEG[] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = ".jpeg";
static char s_pELL [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = "host:elflist.txt";
static char s_pHST [] __attribute__(   (  aligned( 4 ), section( ".data" ), aligned( 1 )  )   ) = "host:";

char g_HDDWD[ 1024 ] __attribute__(   (  aligned( 1 ), section( ".bss"  )  )   );

/* Indexed by g_CMedia ( the device id ) -- MUST have an entry for every id that can
 * reach SMS_FileDirInit, or the strcpy below reads a NULL and crashes. 8 = udpfs. */
char* g_pDevName[ 9 ] = {
 g_pUSB, g_pCDROM, g_pHDD0, g_pCDDA, g_pHOST, g_pDVD, g_pSMB, g_pMMCE, g_pUDPFS
};

SMS_List*    g_pFileList;
int          g_CMedia;
int          g_CUnit;
int          g_PD;
int          g_SMBU;
CDDAContext* g_pCDDACtx;

int SMS_SubContID ( const char* apName ) {

 int retVal = -1;
 int lLen   = strlen ( apName );

 if ( lLen > 4 ) {

  const char* lpExt = apName + lLen - 4;

  if (  !stricmp ( lpExt, s_pMP3 ) ||
        !stricmp ( lpExt, s_pMPA ) ||
        !stricmp ( lpExt, s_pMP2 )
  ) retVal = SMS_SUBCONTAINER_MP3;
  else if (  !stricmp ( lpExt, s_pOGG ) ||
             !stricmp ( lpExt, s_pOGM )
       ) retVal = SMS_SUBCONTAINER_OGG;
  else if (  !stricmp ( lpExt, s_pWMA )  )
   retVal = SMS_SUBCONTAINER_ASF;
  else if (  !stricmp ( lpExt, s_pM4A ) ||
             !stricmp ( lpExt, s_pMP4 )
       ) retVal = SMS_SUBCONTAINER_M4A;
  else if (  !stricmp ( lpExt, s_pAAC )  )
   retVal = SMS_SUBCONTAINER_AAC;
  else if (  !stricmp ( lpExt, s_pAC3 )  )
   retVal = SMS_SUBCONTAINER_AC3;

  if ( retVal == -1 && lLen > 5 ) {

   if (  !stricmp ( lpExt, s_pFLAC )  ) retVal = SMS_SUBCONTAINER_FLAC;

  }  /* end if */

 }  /* end if */

 return retVal;

}  /* end SMS_SubContID */

int SMS_ContID ( const char* apName ) {

 int retVal = -1;
 int lLen   = strlen ( apName );

 if ( lLen > 4 ) {

  const char* lpExt = apName + lLen - 4;

  if (  !stricmp ( lpExt, s_pAVI )  )
   retVal = SMS_CONTAINER_AVI;
  else if (  !stricmp ( lpExt, s_pMPG  )  )
   retVal = SMS_CONTAINER_MPEG_PS;
  else if (  !stricmp ( lpExt, s_pMP3 ) ||
             !stricmp ( lpExt, s_pMPA ) ||
             !stricmp ( lpExt, s_pMP2 )
       ) retVal = SMS_CONTAINER_MP3;
  else if (  !stricmp ( lpExt, s_pOGG ) ||
             !stricmp ( lpExt, s_pOGM )
       ) retVal = SMS_CONTAINER_OGG;
  else if (  !stricmp ( lpExt, s_pWMA )  )
   retVal = SMS_CONTAINER_ASF;
/* .mp4 and .m4a are the SAME file format ( ISO-BMFF ) but want different readers, so they no
 * longer share one id. .m4a keeps SMS_CONTAINER_M4A, whose hdlr handler deletes video tracks --
 * correct for an audio file and it also skips building a video index for nothing. .mp4 goes to
 * SMS_CONTAINER_MOV, which keeps the video track so 'mp4v' ( MPEG-4 Part 2 ) actually reaches
 * the decoder SMS already has. Sending .mp4 to the audio-only reader is why an mp4 used to open
 * as a soundtrack with the music visualiser and no error.
 * This is only the container hint: SMS_GetContainer still probes, so an .mp4 that really is
 * audio-only falls through to the M4A reader on its own. */
  else if (  !stricmp ( lpExt, s_pM4A )  )
   retVal = SMS_CONTAINER_M4A;
  else if (  !stricmp ( lpExt, s_pMP4 )  )
   retVal = SMS_CONTAINER_MOV;
  else if (  !stricmp ( lpExt, s_pMKV )  )
   retVal = SMS_CONTAINER_MKV;
  else if (  !stricmp ( lpExt, s_pAAC )  )
   retVal = SMS_CONTAINER_AAC;
  else if (  !stricmp ( lpExt, s_pAC3 )  )
   retVal = SMS_CONTAINER_AC3;
  else if (  !stricmp ( lpExt, s_pM3U )  )
   retVal = SMS_CONTAINER_M3U;
  else if (  !stricmp ( lpExt, s_pJPG )  )
   retVal = SMS_CONTAINER_JPG;

  if ( retVal == -1 && lLen > 5 ) {

   if (  !stricmp ( --lpExt, s_pDIVX ) ||
         !stricmp (   lpExt, s_pXVID )
   )
    retVal = SMS_CONTAINER_AVI;
   else if (  !stricmp ( lpExt, s_pMPEG )  )
    retVal = SMS_CONTAINER_MPEG_PS;
   else if (  !stricmp ( lpExt, s_pFLAC )  )
    retVal = SMS_CONTAINER_FLAC;
   else if (  !stricmp ( lpExt, s_pJPEG )  )
    retVal = SMS_CONTAINER_JPG;

  }  /* end if */

 }  /* end if */

 return retVal;

}  /* end SMS_ContID */

int SMS_FileID ( const char* apName ) {

 int retVal = GUICON_FILE;
 int lLen   = strlen ( apName );

 if ( lLen > 4 ) {

  const char* lpExt = apName + lLen - 4;

/* .mp4 moved here from the audio group. It was classed as GUICON_MP3 back when .mp4 could only
 * ever play as a soundtrack, and that classification drives three separate things: the browser
 * icon, which of the Play-all filters ( Audio / Video ) the file lands in, and -- since
 * continuous playback was added -- whether finishing it auto-advances to the next file. Leaving
 * an mp4 marked as audio now would give a video a music icon and, worse, chain-play videos like
 * a song queue. .m4a deliberately stays in the audio group; it is the audio-only sibling. */
  if (       !stricmp ( lpExt, s_pAVI  ) ||
             !stricmp ( lpExt, s_pMPG  ) ||
             !stricmp ( lpExt, s_pMP4  ) ||
             !stricmp ( lpExt, s_pOGM  ) ||
             !stricmp ( lpExt, s_pMKV  )
  )
   retVal = GUICON_AVI;
  else if (  !stricmp ( lpExt, s_pMP3 ) ||
             !stricmp ( lpExt, s_pMPA ) ||
             !stricmp ( lpExt, s_pMP2 ) ||
             !stricmp ( lpExt, s_pOGG ) ||
             !stricmp ( lpExt, s_pWMA ) ||
             !stricmp ( lpExt, s_pM4A ) ||
             !stricmp ( lpExt, s_pAAC ) ||
             !stricmp ( lpExt, s_pAC3 )
       )
   retVal = GUICON_MP3;
  else if (  !stricmp ( lpExt, s_pM3U )  )
   retVal = GUICON_M3U;
  else if (  !stricmp ( lpExt, s_pJPG )  )
   retVal = GUICON_PICTURE;

  if ( retVal == GUICON_FILE && lLen > 5 ) {

   if (  !stricmp ( --lpExt, s_pDIVX ) ||
         !stricmp (   lpExt, s_pXVID ) ||
         !stricmp (   lpExt, s_pMPEG )
   )
    retVal = GUICON_AVI;
   else if (  !stricmp ( lpExt, s_pFLAC )  )
    retVal = GUICON_MP3;
   else if (  !stricmp ( lpExt, s_pJPEG )  )
    retVal = GUICON_PICTURE;

  }  /* end if */

 }  /* end if */

 return retVal;

}  /* end SMS_FileID */

static int _append_directory_path ( const char* apPath ) {
 unsigned int lLength = strlen ( g_CWD );
 unsigned int lAppend = ( ( apPath[ 0 ] == '.' && !apPath[ 1 ] ) ||
                          apPath[ 0 ] == '\x01' ) ? 0 : strlen ( apPath );
 unsigned int lSeparator;
 char lSlash = g_CMedia == 4 ? '\\' : '/';
 if ( !lLength || lLength >= SMS_CWD_CAPACITY ) return 0;
 lSeparator = g_CMedia == 4 ? apPath[ 0 ] && lLength > 5 &&
              g_CWD[ lLength - 1 ] != '\\' && apPath[ 0 ] != '\\' :
              g_CWD[ lLength - 1 ] != '/' && apPath[ 0 ] != '/';
 /* A current-directory scan needs no suffix. If the optional slash cannot
  * fit, scan the unchanged directory rather than discarding its entries. */
 if ( !lAppend && lLength + lSeparator >= SMS_CWD_CAPACITY ) lSeparator = 0;
 if ( lSeparator >= SMS_CWD_CAPACITY - lLength ||
      lAppend >= SMS_CWD_CAPACITY - lLength - lSeparator ) return 0;
 if ( lSeparator ) g_CWD[ lLength++ ] = lSlash;
 if ( lAppend ) memcpy ( g_CWD + lLength, apPath, lAppend );
 g_CWD[ lLength + lAppend ] = '\0';
 return 1;
}  /* end _append_directory_path */

void SMS_FileDirInit ( char* apPath ) {

 int           lFD;
 int           lfSort = g_Config.m_BrowserFlags & SMS_BF_SORT;
 SMS_List*     lpDirList;
 SMS_List*     lpFileList;
 SMS_List*     lpList;
 fio_dirent_t  lEntry;
 char          lPath[ 1024 ] __attribute__(   (  aligned( 4 )  )   );
 char*         lpPtr;
 SMS_ListNode* lpNode;

#ifdef BDM
 if (  g_CMedia == 0  ) g_pUSB[ 4 ] = g_CUnit + '0';   /* massN: for EVERY BDM mass unit (USB/MX4SIO/ATA/iLink), not just UMS */
 if (  g_CMedia == 7  ) g_pMMCE[ 4 ] = g_CUnit + '0';   /* mmceN: */
#else
 if (  g_CMedia == 0 && ( g_IOPFlags & SMS_IOPF_UMS )  ) g_pUSB[ 3 ] = g_CUnit + '0';
#endif

 GUI_Status ( STR_READING_MEDIA.m_pStr );

 if ( !g_pFileList )
  g_pFileList = SMS_ListInit ();
 else SMS_ListDestroy ( g_pFileList, 0 );

 if ( apPath[ 0 ] == '\x00' ) {

  strcpy ( g_CWD, g_pDevName[ g_CMedia ] );

/*#ifdef BDM
  if ( g_CMedia == 0 ) *( unsigned int* )&g_CWD[ 5 ] = 0x0000003A;
  else *( unsigned int* )&g_CWD[ 4 ] = 0x0000003A;
#else
  *( unsigned int* )&g_CWD[ 4 ] = 0x0000003A;
#endif*/

  strcat (g_CWD, ":" );

  if ( g_CMedia == 2 ) {

   lFD = fioDopen ( g_CWD );

   strcat ( g_CWD, g_SlashStr );

   if ( lFD >= 0 ) {

    while (  fioDread ( lFD, &lEntry ) > 0  ) {

     if (   !(  ( lEntry.stat.attr  & 1 ) || ( lEntry.stat.mode == 0 )  )   ) SMS_ListPushBack ( g_pFileList, lEntry.name ) -> m_Param = GUICON_PARTITION;

    }  /* end while */

    fioDclose ( lFD );

    if ( lfSort ) SMS_ListSort ( g_pFileList );

   }  /* end if */

   goto end;

  } else if ( g_CMedia == 6 ) {

   SMBLoginInfo* lpInfo =
    g_Config.m_pSMBList ? _lookup_login_info () : NULL;
   int           lMaxEnt = 64;
   ShareEntry_t* lpShare;

   /* A configured share can be opened without legacy RAP NetShareEnum.
    * Windows 11 may allow SMB1 logon/tree-connect but not RAP browsing.
    * Present the preset share as a normal GUICON_SHARE so the existing
    * _action_share path performs SMB_DEVCTL_OPENSHARE with error handling. */
   if ( lpInfo && lpInfo -> m_Share[ 0 ] ) {
    char lShare[ sizeof ( lpInfo -> m_Share ) ];

    strncpy ( lShare, lpInfo -> m_Share, sizeof ( lShare ) - 1 );
    lShare[ sizeof ( lShare ) - 1 ] = '\0';

    SMS_ListPushBack ( g_pFileList, lShare ) -> m_Param = GUICON_SHARE;
    goto end;
   }  /* end if */

   lpShare = ( ShareEntry_t* )memalign (  64, lMaxEnt * sizeof ( ShareEntry_t )  );

   if ( lpShare ) {

    int                  i, lnShares;
    smbGetShareList_in_t lIn;

    lIn.EE_addr = lpShare;
    lIn.maxent  = lMaxEnt;

    /* smbman delivers the share entries ONLY via its own SifSetDma into
     * lIn.EE_addr ( = lpShare ); it never writes the iomanX devctl out-buffer.
     * So pass NULL/0 for buf/buflen -- a non-NULL buf would trigger fileXio's
     * return-buffer path and memcpy a stale IOP rwbuf over the first entries. */
#ifdef BDM
    /* The DMA bypasses the EE D-cache. Write back and invalidate the block
     * BEFORE the synchronous devctl: recycled heap memory can still have dirty
     * lines, and a flush after the DMA would write them over the entries. */
    SyncDCache (  lpShare, ( char* )lpShare + lMaxEnt * sizeof ( ShareEntry_t )  );
    lnShares = fileXioDevctl (  g_pSMBS, SMB_DEVCTL_GETSHARELIST, &lIn, sizeof ( lIn ), NULL, 0  );
#else
    lnShares = 0;   /* smbman SMB is BDM-only -> no shares in the legacy build */
#endif

    for ( i = 0; i < lnShares; ++i ) {

     char* lpShName;
     int   lShLen;

/* Force-terminate the network-supplied 256-byte fields: a malicious/buggy SMB server
 * can send a ShareName/Comment with no NUL, and the strlen/strcpy/strcat below would
 * then read past the entry ( OOB read ). */
     lpShare[ i ].ShareName   [ 255 ] = '\x00';
     lpShare[ i ].ShareComment[ 255 ] = '\x00';

     lpShName = lpShare[ i ].ShareName;
     lShLen   = strlen ( lpShName );

     if (  lShLen && lpShName[ lShLen - 1 ] != '$'  ) {  /* skip admin ( $ ) shares */

      char* lpName = ( char* )malloc (  lShLen + strlen ( lpShare[ i ].ShareComment ) + 4  );

      if ( lpName ) {

       strcpy ( lpName, lpShName                 );
       strcat ( lpName, g_ColonSStr              );
       strcat ( lpName, lpShare[ i ].ShareComment );

       SMS_ListPushBack ( g_pFileList, lpName ) -> m_Param = GUICON_SHARE;

       free ( lpName );

      }  /* end if */

     }  /* end if */

    }  /* end for */

    free ( lpShare );

    if ( lfSort ) SMS_ListSort ( g_pFileList );

   }  /* end if */

   goto end;

  }  /* end if */

 }  /* end if */

 if ( !_append_directory_path ( apPath ) ) goto end;
 lpDirList  = SMS_ListInit ();
 lpFileList = SMS_ListInit ();

 if ( g_CMedia == 1 && g_pCDDACtx ) {

  const CDDADirectory* lpDirs  = CDDA_DirectoryList ( g_pCDDACtx );
  const CDDADirectory* lpDir   = NULL;

  if ( !apPath[ 0 ] )

   *( int* )&lPath[ 0 ] = 0x2E;

  else if ( apPath[ 0 ] != '\x01' ) strcpy ( lPath, apPath );

  while ( lpDirs ) {

   if (  !strcmp ( lpDirs -> m_pName, lPath )  ) {

    lpDir = lpDirs;

    if ( apPath[ 0 ] ) break;

   } else if ( !apPath[ 0 ] ) SMS_ListPushBack ( lpDirList, lpDirs -> m_pName ) -> m_Param = GUICON_FOLDER;

   lpDirs = lpDirs -> m_pNext;

  }  /* end while */

  if ( lpDir ) {

   CDDAFile* lpFiles = CDDA_GetFileList ( g_pCDDACtx, lpDir );

   if ( lpFiles ) {

    CDDAFile* lpFile = lpFiles;

    while ( lpFile ) {

     SMS_ListPushBack ( lpFileList, lpFile -> m_pName ) -> m_Param = SMS_FileID ( lpFile -> m_pName );

     lpFile = lpFile -> m_pNext;

    }  /* end while */

    CDDA_DestroyFileList ( lpFiles );

   }  /* end if */

  }  /* end if */

  strcpy ( g_CWD, g_pCDDAFS );
  strcat ( g_CWD, apPath    );

 } else if ( g_CMedia != 3 ) {

  if ( g_CMedia == 4 && !apPath[ 0 ] ) {

   FileContext* lpFileCtx = STIO_InitFileContext ( s_pELL, NULL );

   if ( lpFileCtx ) {

    char lBuf [ 1024 ];
    int  lID;

    while ( 1 ) {

     File_GetString (  lpFileCtx, lBuf, sizeof ( lBuf )  );

     if ( !lBuf[ 0 ] ) {

      if (  FILE_EOF( lpFileCtx )  )

       break;

      else continue;

     }  /* end if */

     if ( strlen ( lBuf ) >= sizeof ( lPath ) - strlen ( s_pHST ) ) continue;
     strcpy ( lPath, s_pHST );
     strcat ( lPath, lBuf   );

     lID = fioOpen ( lPath, O_RDONLY );

     if ( lID >= 0 ) {

      fioClose ( lID );
      lpList = lpFileList;
      lID    = SMS_FileID ( lBuf );

     } else {

      lID = fioDopen ( lPath );

      if ( lID >= 0 ) {

       fioDclose ( lID );
       lpList = lpDirList;
       lID    = GUICON_FOLDER;

      } else continue;

     }  /* end else */

     SMS_ListPushBack ( lpList, lBuf ) -> m_Param = lID;

    }  /* end while */

    lpFileCtx -> Destroy ( lpFileCtx );

   } else goto doScan;

  } else {
doScan:
   lFD = fioDopen ( g_CWD );

   if ( lFD >= 0 ) {

    unsigned int lLength = strlen ( g_CWD );

    strcpy ( lPath, g_CWD );

    if ( lPath[ lLength - 1 ] != '\\' && lPath[ lLength - 1 ] != '/' &&
         lLength + 1 < sizeof ( lPath ) ) lPath[ lLength++ ] = '\\';

    lPath[ lLength ] = '\0';
    lpPtr = lPath + lLength;

    while (  fioDread ( lFD, &lEntry ) > 0  ) {

     int lID;

     if ( !lEntry.stat.mode ) {

      /* Some devices omit the entry type and require a full-path probe.
       * Skip only that entry when the probe path cannot fit. */
      if ( lLength == sizeof ( lPath ) - 1 ||
           strlen ( lEntry.name ) >= sizeof ( lPath ) - lLength ) continue;
      strcpy ( lpPtr, lEntry.name );

      lID = fioOpen ( lPath, O_RDONLY );

      if ( lID >= 0 ) {

       fioClose ( lID );
       lEntry.stat.mode = FIO_SO_IFREG;

      } else {

       lID = fioDopen ( lPath );

       if ( lID >= 0 ) {

        fioDclose ( lID );
        lEntry.stat.mode = FIO_SO_IFDIR;

       } else continue;

      }  /* end else */

     }  /* end if */

     if ( lEntry.stat.mode & FIO_SO_IFDIR ) {

      if (  !strcmp ( lEntry.name, "."  ) ||
            !strcmp ( lEntry.name, ".." )
      ) continue;

      lpList = lpDirList;
      lID    = GUICON_FOLDER;

     } else if ( lEntry.stat.mode & FIO_SO_IFREG ) {

      lpList = lpFileList;
      lID    = SMS_FileID ( lEntry.name );

     } else continue;

     SMS_ListPushBack ( lpList, lEntry.name ) -> m_Param = lID;

    }  /* end while */

    fioDclose ( lFD );

   }  /* end if */

  }  /* end else */

 } else {


 }  /* end else */

 if ( lfSort ) {

  SMS_ListSort ( lpDirList  );
  SMS_ListSort ( lpFileList );

 }  /* end if */

 lpNode = lpFileList -> m_pHead;

 while ( lpNode ) {

  if ( lpNode -> m_Param == GUICON_AVI ) {

   int lLen = strlen (  _STR( lpNode )  );
   int lPos;

   if (  _STR( lpNode )[ lLen - 4 ] == '.'  )
    lPos = lLen - 3;
   else lPos = lLen - 4;

   strcpy (  lPath, _STR( lpNode )    );
   strcpy (  lPath + lPos, g_pSrtStr  );

   if (  SMS_ListFindI ( lpFileList, lPath )  ) {
setSub:
    lpNode -> m_Param = GUICON_AVIS;
    goto next;

   }  /* end if */

   strcpy ( lPath + lPos, g_pSubStr );

   if (  SMS_ListFindI ( lpFileList, lPath )  ) goto setSub;

   strcpy ( lPath + lPos, g_pTxtStr );

   if (  SMS_ListFindI ( lpFileList, lPath )  ) goto setSub;

  }  /* end if */
next:
  lpNode = lpNode -> m_pNext;

 }  /* end while */

 SMS_ListAppend ( g_pFileList, lpDirList  );
 SMS_ListAppend ( g_pFileList, lpFileList );

 SMS_ListDestroy ( lpDirList,  1 );
 SMS_ListDestroy ( lpFileList, 1 );
end:
 GUI_Status ( g_CWD );

 if ( g_CMedia & 1 )
  CDVD_Stop ();
 else if ( g_CMedia == 2 ) {
  if ( apPath[ 0 ] == '\x00' )
   g_HDDWD[ 0 ] = '\x00';
  else strcpy ( g_HDDWD, g_CWD );
 }  /* end if */

}  /* end SMS_FileDirInit */
