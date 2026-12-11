/*
#     ___  _ _      ___
#    |    | | |    |
# ___|    |   | ___|    PS2DEV Open Source Project.
#----------------------------------------------------------
# (c) 2006 Eugene Plotnikov <e-plotnikov@operamail.com>
# Licenced under Academic Free License version 2.0
# Review ps2sdk README & LICENSE files for further details.
#
*/
#include "SMS.h"
#include "SMS_GUI.h"
#include "SMS_Watched.h"
#include "SMS_GS.h"
#include "SMS_Config.h"
#include "SMS_Locale.h"
#include "SMS_VIF.h"
#include "SMS_List.h"
#include "SMS_GUIcons.h"
#include "SMS_PAD.h"
#include "SMS_DMA.h"
#include "SMS_FileDir.h"
#include "SMS_FileContext.h"
#include "SMS_CDVD.h"
#include "SMS_SPU.h"
#include "SMS_Sounds.h"
#include "SMS_RC.h"
#include "SMS_IOP.h"
#include "SMS_SMB.h"

#include <kernel.h>
#include <malloc.h>
#include <fileio.h>
#include <fileXio_rpc.h>
#include <stdio.h>
#include <string.h>

typedef struct _DevMenuItem {

 int            m_XOffset;
 int            m_DevID;
 int            m_UnitID;
 u64*           m_pGSPacket;

} _DevMenuItem;

#ifdef BDM
extern unsigned int g_Mx4sioMask;
extern unsigned int g_AtaMask;
extern unsigned int g_IlinkMask;
#endif
extern int g_CurDiscDVDV;   /* cached at disc mount: 1 = DVD-Video ( -> DVDVID ), 0 = data DVD */

/* MX4SIO / ATA / iLink units are all mass: devices (m_DevID == 0) but each gets a
 * distinct browser icon. Compute the icon index ONLY at draw time -- m_DevID itself
 * MUST stay the real device id (0), because it is copied to g_CMedia and indexes the
 * device-name / file-dir tables; a fake id there reads out of bounds and crashes
 * (NULL strcpy in SMS_FileDirInit). Icon slots: 7=MX4SIO, 8=ATA, 9=iLink, 10=MMCE. */
static int _dev_icon_index ( _DevMenuItem* apItem ) {
#ifdef BDM
 if ( apItem -> m_DevID == 0 ) {
  unsigned int lBit = 1 << apItem -> m_UnitID;
  if ( g_Mx4sioMask & lBit ) return 7;
  if ( g_AtaMask    & lBit ) return 8;
  if ( g_IlinkMask  & lBit ) return 9;
 }  /* end if */
 if ( apItem -> m_DevID == 7 ) return 10;   /* MMCE ( mmce0:/mmce1: ) */
/* udpfs is an iomanX device, NOT a BDM mass unit, so it has no mass bitmask to test --
 * it is identified by its device id alone. It reuses the SMB / network icon ( 6 ): the
 * two are mutually exclusive ( one EMAC3 NIC ), so they can never be on screen at once.
 * This MUST be explicit: the `return apItem -> m_DevID` fallthrough below would map
 * id 8 onto icon 8 = the ATA icon. */
 if ( apItem -> m_DevID == 8 ) return 6;    /* udpfs: network drive */
#endif
 /* Disc sub-type icons -- the device id alone can't tell audio-vs-data CD or
  * video-vs-data DVD. A WORKING audio CD is mounted as id 1 ( CDROM ) with a live
  * g_pCDDACtx ( HandleMount remaps 3 -> 1 on CDDA_InitContext success ); a data CD is
  * id 1 with no ctx. DVD-Video vs data DVD is cached in g_CurDiscDVDV at mount. A
  * mount left at id 3 means CDDA_InitContext FAILED -> the CD/DVD error icon. */
 if ( apItem -> m_DevID == 1 ) return g_pCDDACtx    ? 3  : 1;   /* audio CD -> CDDA, data CD -> CDROM  */
 if ( apItem -> m_DevID == 3 ) return 12;                       /* CDDA init failed -> CDVDERROR       */
 if ( apItem -> m_DevID == 5 ) return g_CurDiscDVDV ? 11 : 5;   /* DVD-Video -> DVDVID, data DVD -> DVD */
 return apItem -> m_DevID;
}

typedef struct GUIDevMenu {

 DECLARE_GUI_OBJECT()

 SMS_List*      m_pDevList;
 SMS_ListNode*  m_pActive;
 SMS_ListNode*  m_pSelected;
 int            m_XOffset;
 u64*           m_pSelRect;
 u64*           m_pActRect;
 unsigned int*  m_pColor;

} GUIDevMenu;

static GSLoadImage s_BitBlt;

static void GUIDevMenu_RenderSelRect ( GUIDevMenu* apMenu, _DevMenuItem* apActive, _DevMenuItem* apSelected ) {

/* Selection marker ( per graphics, item 25 ): the rounded highlight frames are
 * replaced by a small white arrow -- an 8x3 upward-pointing triangle with its tip
 * at Y = 54, centred under the device icon the user is choosing. m_pActRect was
 * initialized to a GS no-op at allocation and is no longer drawn to.
 *
 * ⚠ KEEP THE ARROW WHOLLY ABOVE LOGICAL ROW 58. There is no arrow-specific erase:
 * the old arrow vanishes only because the device strip's own background restore
 * blit below -- GS_L2P( 0, 0, LWidth, 59 ), i.e. rows 0..58 -- happens to cover it.
 * Anything at row 59+ is instead inside the FILE LIST's restore band ( see
 * SMS_GUIFileMenu.c, SMS_InitBitBlt at Y = 59 ), which leaves two artefacts:
 * the previous arrow's uncovered rows survive as a stray sliver under the
 * device you just moved off, and a file-list repaint clips rows off the live one.
 * A stray row is then baked in permanently by the desktop shadow re-capture
 * ( GS_StoreImage in SMS_GUIDesktop.c ) on the next full rebuild, e.g. returning
 * from the player -- which is why a ghost could end up under the WRONG device.
 *
 * The margin is not merely cosmetic: GS_L2P scales by the PAR and truncates
 * ( vftoi0 ), while GS_XYZ scales by the SAME PAR keeping 1/16-pel ( vftoi4 ), so
 * the erase rect rounds DOWN while the vertex does not. At PAL's 1.0667 that
 * costs most of a row on its own. 54..57 clears both traps in every video mode. */
 u64* lpDMA = apMenu -> m_pSelRect;
 int  lCX   = apSelected -> m_XOffset + 24;   /* centre of the 48px device icon */

 ( void )apActive;

 lpDMA[ 0 ] = GIF_TAG( 1, 1, 0, 0, GIFTAG_FLG_REGLIST, 6 );
 lpDMA[ 1 ] = GIFTAG_REGS_PRIM            | ( GIFTAG_REGS_RGBAQ <<  4 ) |
              ( GIFTAG_REGS_XYZ2  <<  8 ) | ( GIFTAG_REGS_XYZ2  << 12 ) |
              ( GIFTAG_REGS_XYZ2  << 16 ) | ( GIFTAG_REGS_NOP   << 20 );
 lpDMA[ 2 ] = GS_SET_PRIM( GS_PRIM_PRIM_TRIANGLE, 0, 0, 0, 1, 1, 0, 0, 0 );
 lpDMA[ 3 ] = GS_SET_RGBAQ( 0xFF, 0xFF, 0xFF, 0x80, 0x00 );
 lpDMA[ 4 ] = GS_XYZ( lCX,     54, 0 );   /* tip                 */
 lpDMA[ 5 ] = GS_XYZ( lCX - 4, 57, 0 );   /* base left           */
 lpDMA[ 6 ] = GS_XYZ( lCX + 4, 57, 0 );   /* base right          */
 lpDMA[ 7 ] = 0UL;

}  /* end GUIDevMenu_RenderSelRect */

static void GUIDevMenu_Render ( GUIObject* apObj, int aCtx ) {

 GUIDevMenu*   lpMenu = ( GUIDevMenu* )apObj;
 SMS_ListNode* lpNode = lpMenu -> m_pDevList -> m_pHead;
 int           lIdx   = 0;

 if ( !lpMenu -> m_pGSPacket ) {

  int            lPktSize = GS_RRT_PACKET_SIZE() + GS_TXT_PACKET_SIZE( STR_AVAILABLE_MEDIA.m_Len );
  int            lCumSize = lPktSize;
  int            lX, lY, lW, lH;
  u64            lXYXY;
  u64*           lpDMA;
  SMS_ListNode*  lpRNode = lpNode;

  lpMenu -> m_XOffset = GSFont_WidthEx ( STR_AVAILABLE_MEDIA.m_pStr, STR_AVAILABLE_MEDIA.m_Len, 6 );

  if ( !lpRNode ) lCumSize += GS_TXT_PACKET_SIZE( STR_NONE.m_Len );

  lpDMA = GSContext_NewList ( lCumSize );

  GS_RenderRoundRect (
   ( GSRoundRectPacket* )( lpDMA - 2 ), 0, 1, g_GSCtx.m_Width - 1, 54, -8,
   g_Palette[ *lpMenu -> m_pColor - 1 ]
  );
  *( lpDMA - 1 ) = VIF_DIRECT( lCumSize >> 1 );
  g_GSCtx.m_TextColor = 0;
  GSFont_RenderEx (
   STR_AVAILABLE_MEDIA.m_pStr, STR_AVAILABLE_MEDIA.m_Len,
   8, 12, lpDMA + GS_RRT_PACKET_SIZE(), 6, 0
  );

  if ( !lpRNode ) GSFont_Render (
                   STR_NONE.m_pStr, STR_NONE.m_Len,
                   lpMenu -> m_XOffset, 12, lpDMA + lPktSize
                  );

  lpMenu -> m_pGSPacket = lpDMA;

  if ( lpMenu -> m_pActRect && lpMenu -> m_pActive ) GUIDevMenu_RenderSelRect (  lpMenu, ( _DevMenuItem* )( unsigned int )lpMenu -> m_pActive -> m_Param, ( _DevMenuItem* )( unsigned int )lpMenu -> m_pSelected -> m_Param  );

  lXYXY = GS_L2P ( 0, 0, g_GSCtx.m_LWidth, 59 );   /* rows 0..58: panel + the Y=54..57 selection arrow */
  lX = ( lXYXY >>  0 ) & 0xFFFF;
  lY = ( lXYXY >> 16 ) & 0xFFFF;
  lW = ( lXYXY >> 32 ) & 0xFFFF;
  lH = ( lXYXY >> 48 ) & 0xFFFF;
  GS_InitLoadImage (
   UNCACHED_SEG( &s_BitBlt ), 0, g_GSCtx.m_DrawCtx[ 0 ].m_FRAMEVal.FBW,
   g_GSCtx.m_DrawCtx[ 0 ].m_FRAMEVal.PSM, lX, lY, lW, lH
  );

  if ( lpRNode ) {

   while ( lpRNode ) {

    _DevMenuItem* lpItem = ( _DevMenuItem* )( unsigned int )lpRNode -> m_Param;

    lpItem -> m_XOffset = lpMenu -> m_XOffset + 54 * lIdx++;

    GUI_DrawIcon (
     _dev_icon_index ( lpItem ), lpItem -> m_XOffset, 2, GUIcon_Device,
     UNCACHED_SEG( lpItem -> m_pGSPacket )
    );

    lpRNode = lpRNode -> m_pNext;

   }  /* end while */

   GUIDevMenu_RenderSelRect (  lpMenu, ( _DevMenuItem* )( unsigned int )lpMenu -> m_pActive -> m_Param, ( _DevMenuItem* )( unsigned int )lpMenu -> m_pSelected -> m_Param  );

  }  /* end if */

 }  /* end if */

 GSContext_CallList ( aCtx, lpMenu -> m_pGSPacket );

 if ( lpNode ) {

  while ( lpNode ) {

   _DevMenuItem* lpItem = ( _DevMenuItem* )( unsigned int )lpNode -> m_Param;

   GSContext_CallList2 ( aCtx, lpItem -> m_pGSPacket );

   lpNode = lpNode -> m_pNext;

  }  /* end while */

  GSContext_CallList ( aCtx, lpMenu -> m_pActRect );
  GSContext_CallList ( aCtx, lpMenu -> m_pSelRect );

 }  /* end if */

}  /* end GUIDevMenu_Render */

static int GUIDevMenu_Redraw ( GUIDevMenu* apMenu ) {

 GUIObject_Cleanup (  ( GUIObject* )apMenu  );

 GSContext_NewPacket ( 1, 0, GSPaintMethod_Init );
 GSContext_CallList2 (  1, ( u64*           )&s_BitBlt  );
 GUIDevMenu_Render (  ( GUIObject* )apMenu, 1  );
 *( int* )UNCACHED_SEG(  ( char* )&s_BitBlt + 132  ) = ( int )g_GSCtx.m_pDBuf;
 GS_VSync2 ( g_GSCtx.m_DrawDelay );
 GSContext_Flush ( 1, GSFlushMethod_KeepLists );

 return GUIHResult_Handled;

}  /* end GUIDevMenu_Redraw */

static int GUIDevMenu_HandleMount ( GUIDevMenu* apMenu, unsigned int aMount, u64           aMsg ) {

 int       lDevID = (  aMount & ~( GUI_MSG_MOUNT_BIT >> 16 )  ) - 1;
 SMS_List* lpList = apMenu -> m_pDevList;
 char      lDevName[ 16 ];

#ifdef BDM
 /* MMCE ( GUI_MSG_MMCE = 0x90000 ) decodes to raw id 8 because its natural slot
  * (0x80000) is taken by GUI_MSG_LOGIN; map it back to the real device id 7.
  * UDPFS ( GUI_MSG_UDPFS = 0xA0000 ) inherits that one-ahead shift -> raw 9 -> id 8.
  * The `else` is load-bearing: as two independent ifs, udpfs's 9 -> 8 would fall
  * straight into the 8 -> 7 line and land on MMCE's device id. */
 if      ( lDevID == 9 ) lDevID = 8;
 else if ( lDevID == 8 ) lDevID = 7;
#endif

 if (  aMount & ( GUI_MSG_MOUNT_BIT >> 16 )  ) {

  _DevMenuItem* lpItem;

  if ( lDevID == 6 ) {

   if ( g_SMBUnit < 0 ) {

    char        lBuff[ 512 ];
    const char* lpStage;

    /* Self-diagnosing failure: surface the numeric g_SMBError and a short stage
     * label so a failed connect reveals CONN (TCP connect to IP:port failed)
     * vs PROTO (SMB negotiate failed) vs LOGON (bad credentials). The codes are
     * smbman's SMB_DEVCTL_LOGON_ERR_* ( defined in SMS_SMB.h ); g_SMBError holds
     * the raw devctl return ( <0 ), so test the absolute value too. */
    switch (  g_SMBError < 0 ? -g_SMBError : g_SMBError  )  {

     case SMB_DEVCTL_LOGON_ERR_CONN:  lpStage = "CONN";  break;
     case SMB_DEVCTL_LOGON_ERR_PROT:  lpStage = "PROTO"; break;
     case SMB_DEVCTL_LOGON_ERR_LOGON: lpStage = "LOGON"; break;
     default:                         lpStage = "CONN";

    }  /* end switch */

    sprintf (
     lBuff, "SMB FAIL [%s] err=%d srv=%d", lpStage, g_SMBError, g_SMBServerError
    );

    GUI_Error ( lBuff );

    return GUIHResult_Handled;

   } else {

    g_IOPFlags |= SMS_IOPF_SMBLOGIN;
    SMS_IOPSetXLT ();

   }  /* end else */

  }  /* end if */

  lpItem = ( _DevMenuItem* )malloc (  sizeof ( _DevMenuItem )  );
  strcpy ( lDevName, g_pDevName[ lDevID ] );

  if ( lDevID == 3 ) {

   g_pCDDACtx = CDDA_InitContext ( 0UL );

   if ( g_pCDDACtx ) lDevID = 1;

  }  /* end if */

  if ( lDevID == 0 || lDevID == 7 ) {   /* mass ( massN: ) or MMCE ( mmceN: ) -- both carry a unit digit */
   unsigned char lUnitID = ( aMsg >> 56 ) & 15;
#ifdef BDM
   lDevName[ 4 ]      = lUnitID + '0';
#else
   lDevName[ 3 ]      = lUnitID + '0';
#endif
   lpItem -> m_UnitID = lUnitID;
  }  /* end if */

  SMS_ListPushBack ( lpList, lDevName ) -> m_Param = ( unsigned int )lpItem;

  lpItem -> m_DevID     = lDevID;
  lpItem -> m_XOffset   = apMenu -> m_XOffset + 54 * ( lpList -> m_Size - 1 );
  lpItem -> m_pGSPacket = SMS_SyncMalloc ( 256 );

  if ( lpList -> m_Size == 1 ) {

   {  /* m_pActRect is kept ( Render submits both lists ) but is now a permanent GS
       * no-op; m_pSelRect holds the 4-qword arrow packet built by RenderSelRect. */
    int i;
    apMenu -> m_pActRect = GSContext_NewList ( 2 );
    apMenu -> m_pActRect[ 0 ] = GIF_TAG( 0, 1, 0, 0, 0, 0 );   /* NLOOP=0 -> draws nothing */
    apMenu -> m_pActRect[ 1 ] = 0UL;
    apMenu -> m_pSelRect = GSContext_NewList ( 8 );
    for ( i = 0; i < 8; ++i ) apMenu -> m_pSelRect[ i ] = 0UL;  /* benign until first render */
   }

   GUIDevMenu_RenderSelRect ( apMenu, lpItem, lpItem );

   apMenu -> m_pActive   =
   apMenu -> m_pSelected = lpList -> m_pTail;

   g_CMedia = lDevID;
   g_CUnit  = lpItem -> m_UnitID;

   GUI_PostMessage ( GUI_MSG_MEDIA_SELECTED );

  } else {

   if (  ( lDevID & 1 ) && g_pCDDACtx  ) CDVD_Stop ();

   GUI_Status ( g_CWD );

  }  /* end else */

  if ( lDevID == 0 || lDevID == 4 || lDevID == 6 ) SPU_PlaySound ( SMSound_Mount, g_Config.m_PlayerVolume );

 } else {

  SMS_ListNode* lpNode = lpList -> m_pHead;
  u64           lMsg;

  if ( lDevID == 3 && g_pCDDACtx ) {

   CDDA_DestroyContext ( g_pCDDACtx );

   g_pCDDACtx = NULL;
   lDevID     = 1;

  }  /* end if */

  while ( lpNode ) {

   _DevMenuItem* lpItem = ( _DevMenuItem* )( unsigned int )lpNode -> m_Param;

   if ( lpItem -> m_DevID == lDevID ) {

/* MMCE ( 7 ) carries a unit digit just like mass ( 0 ) -- mmce0:/mmce1: -- so it must be
 * unit-matched here too. The mount side already does this ( see the lDevID == 0 || lDevID == 7
 * test above ); only the REMOVE side was left mass-only, so unmounting mmce1: matched the
 * first MMCE node in the list and could tear down mmce0: instead. */
    if (   ( lDevID == 0 || lDevID == 7 ) && lpItem -> m_UnitID != (  ( aMsg >> 56 ) & 15  )   ) goto next;

    SMS_ListNode* lpCurNode = lpNode -> m_pNext;

    while ( lpCurNode ) {

     _DevMenuItem* lpCurItem = ( _DevMenuItem* )( unsigned int )lpCurNode -> m_Param;

     lpCurItem -> m_XOffset -= 55;
     GUI_DrawIcon (
      _dev_icon_index ( lpCurItem ),
      lpCurItem -> m_XOffset, 2, GUIcon_Device,
      UNCACHED_SEG( lpCurItem -> m_pGSPacket )
     );
     lpCurNode = lpCurNode -> m_pNext;

    }  /* end while */

    if ( apMenu -> m_pActive   == lpNode ) apMenu -> m_pActive   = lpNode -> m_pPrev ? lpNode -> m_pPrev : lpNode -> m_pNext;
    if ( apMenu -> m_pSelected == lpNode ) apMenu -> m_pSelected = lpNode -> m_pPrev ? lpNode -> m_pPrev : lpNode -> m_pNext;

    SMS_ListRemove ( lpList, lpNode );

    free ( lpItem -> m_pGSPacket );
    free ( lpItem );

    if ( apMenu -> m_pActive ) {

     int lNewMedia = (  ( _DevMenuItem* )( unsigned int )apMenu -> m_pActive -> m_Param  ) -> m_DevID;

     if ( g_CMedia != lNewMedia ) {

      lMsg     = GUI_MSG_MEDIA_SELECTED;
      g_CMedia = lNewMedia;
      g_CUnit  = (  ( _DevMenuItem* )( unsigned int )apMenu -> m_pActive -> m_Param  ) -> m_UnitID;

     } else lMsg = 0UL;

     GUIDevMenu_RenderSelRect (  apMenu, ( _DevMenuItem* )( unsigned int )apMenu -> m_pActive -> m_Param, ( _DevMenuItem* )( unsigned int )apMenu -> m_pSelected -> m_Param  );

    } else lMsg = GUI_MSG_MEDIA_REMOVED;

    GUI_PostMessage ( lMsg );

    if ( lDevID == 0 || lDevID == 4 || lDevID == 6 ) SPU_PlaySound ( SMSound_UMount, g_Config.m_PlayerVolume );

    if ( lDevID == 6 ) GUI_PostMessage ( GUI_MSG_MOUNT_BIT | GUI_MSG_LOGIN );

    break;

   }  /* end if */
next:
   lpNode = lpNode -> m_pNext;

  }  /* end while */

  if ( !lpList -> m_Size ) {

   GSContext_DeleteList ( apMenu -> m_pActRect );
   GSContext_DeleteList ( apMenu -> m_pSelRect );

   g_CMedia = -1;
   GUI_Status ( STR_WAITING_FOR_MEDIA.m_pStr );

  }  /* end if */

 }  /* end else */

 return GUIDevMenu_Redraw ( apMenu );

}  /* end GUIDevMenu_HandleMount */

static int GUIDevMenu_HandlePad ( GUIDevMenu* apMenu, unsigned int aPad ) {

 int retVal       = GUIHResult_Void;
 SMS_List* lpList = apMenu -> m_pDevList;

 if ( lpList -> m_Size ) {

  if ( aPad == SMS_PAD_LEFT ) {

   apMenu -> m_pSelected = apMenu -> m_pSelected -> m_pPrev ? apMenu -> m_pSelected -> m_pPrev : lpList -> m_pTail;
   goto redraw;

  } else if ( aPad == SMS_PAD_RIGHT ) {

   apMenu -> m_pSelected = apMenu -> m_pSelected -> m_pNext ? apMenu -> m_pSelected -> m_pNext : lpList -> m_pHead;
redraw:
   GUIDevMenu_RenderSelRect (  apMenu, ( _DevMenuItem* )( unsigned int )apMenu -> m_pActive -> m_Param, ( _DevMenuItem* )( unsigned int )apMenu -> m_pSelected -> m_Param  );
   GUIDevMenu_Redraw ( apMenu );

   retVal = GUIHResult_Handled;

  }  /* end if */

 }  /* end if */

 if ( aPad == SMS_PAD_UP || aPad == SMS_PAD_DOWN ) {

  retVal = GUIHResult_ChangeFocus;

 } else if ( aPad == RC_PLAY || aPad == RC_ENTER || aPad == SMS_PAD_CROSS ) {

  if ( apMenu -> m_pSelected ) {

   _DevMenuItem* lpItem = ( _DevMenuItem* )( unsigned int )apMenu -> m_pSelected -> m_Param; 

   apMenu -> m_pActive = apMenu -> m_pSelected;
   GUIDevMenu_RenderSelRect (  apMenu, ( _DevMenuItem* )( unsigned int )apMenu -> m_pActive -> m_Param, ( _DevMenuItem* )( unsigned int )apMenu -> m_pSelected -> m_Param  );
   GUIDevMenu_Redraw ( apMenu );

   g_CMedia = lpItem -> m_DevID;
   g_CUnit  = lpItem -> m_UnitID;

   SPU_PlaySound ( SMSound_PAD, g_Config.m_PlayerVolume );
   GUI_PostMessage ( GUI_MSG_MEDIA_SELECTED );

   retVal = GUIHResult_Handled;

  }  /* end if */

 }  /* end if */

 return retVal;

}  /* end GUIDevMenu_HandlePad */

SMBLoginInfo* _lookup_login_info ( void ) {

 SMBLoginInfo* retVal = NULL;
 SMS_ListNode* lpNode = g_Config.m_pSMBList -> m_pHead;

 if ( g_Config.m_SMBIP[ 0 ] ) while ( lpNode ) {

  SMBLoginInfo* lpTestInfo = ( SMBLoginInfo* )( unsigned int )lpNode -> m_Param;

  if (  !strcmp ( g_Config.m_SMBIP, lpTestInfo -> m_ServerIP )  ) {
   retVal = lpTestInfo;
   break;
  }  /* end if */

  lpNode = lpNode -> m_pNext;

 }  /* end while */

/* Fall back to the FIRST configured server ( list head ), not the walked-off lpNode:
 * when m_SMBIP is set but matches no server, the loop above exits with lpNode == NULL,
 * so the old `lpNode -> m_Param` NULL-deref'd ( froze on Refresh / SMB-select ). Also
 * tolerate an empty list -> return NULL, which every caller already checks. */
 if ( !retVal ) {
  SMS_ListNode* lpHead = g_Config.m_pSMBList -> m_pHead;
  if ( lpHead ) retVal = ( SMBLoginInfo* )( unsigned int )lpHead -> m_Param;
 }  /* end if */

 return retVal;

}  /* end _lookup_login_info */

/* Synchronous smbman logon. smbman blocks inside the devctl and returns the
 * result directly ( there is no async SIF login callback any more ), so unlike
 * the legacy SMB_IOCTL_LOGIN we set g_SMBUnit / g_SMBError here. Returns the
 * devctl result ( 0 on success, < 0 / a SMB_DEVCTL_LOGON_ERR_* code on error ). */
int _smb_logon ( void ) {

 int           lRes;
#ifdef BDM
 int           lTry;
 int           lWait;
#endif
 smbLogOn_in_t lLogOn;
 SMBLoginInfo* lpInfo = _lookup_login_info ();

 if ( !lpInfo ) {
  g_SMBUnit  = -1;
  g_SMBError = SMB_DEVCTL_LOGON_ERR_CONN;
  SMS_WatchedServer ( NULL, 0 );
  return -1;
 }  /* end if */

 memset ( &lLogOn, 0, sizeof ( lLogOn ) );

 strncpy ( lLogOn.serverIP, lpInfo -> m_ServerIP, 15 );
 lLogOn.serverPort = lpInfo -> m_Port ? lpInfo -> m_Port : 445;

 strncpy ( lLogOn.User, lpInfo -> m_UserName, 255 );
 strncpy ( lLogOn.Password, lpInfo -> m_Password, 255 );

 lLogOn.PasswordType = lpInfo -> m_Password[ 0 ]
  ? PLAINTEXT_PASSWORD
  : NO_PASSWORD;

#ifdef BDM
 lRes = -SMB_DEVCTL_LOGON_ERR_CONN;

 for ( lTry = 0; lTry < 3; ++lTry ) {
  lRes = fileXioDevctl (
   g_pSMBS,
   SMB_DEVCTL_LOGON,
   &lLogOn,
   sizeof ( lLogOn ),
   NULL,
   0
  );

  if ( lRes != -SMB_DEVCTL_LOGON_ERR_CONN )
   break;

  if ( lTry < 2 ) {
   /*
    * EE-side delay. The IOP network stack continues running while
    * the EE waits here. Approximately one second in this build.
    */
   for ( lWait = 0; lWait < 40; ++lWait )
    nopdelay ();
  }  /* end if */
 }  /* end for */
#else
 lRes = -1;  /* smbman SMB is BDM-only */
#endif

 if ( lRes == 0 ) {
  g_SMBUnit        = 0;
  g_SMBError       = 0;
  g_SMBServerError = 0;
  g_IOPFlags      |= SMS_IOPF_SMBLOGIN;
  SMS_WatchedServer ( lLogOn.serverIP, lLogOn.serverPort );   /* the server really logged on to */
 } else {
  g_SMBUnit        = -1;
  g_SMBError       = lRes;
  g_SMBServerError = 0;
  SMS_WatchedServer ( NULL, 0 );
 }  /* end else */

 return lRes;

}  /* end _smb_logon */

static int GUIDevMenu_HandleEvent ( GUIObject* apObj, u64           anEvent ) {

 int         retVal = GUIHResult_Void;
 GUIDevMenu* lpMenu = ( GUIDevMenu* )apObj;

 if ( anEvent & GUI_MSG_MOUNT_MASK ) {

  int lDevID = ( anEvent >> 16 ) & 0xFF;

  if ( lDevID == 0x18 ) {

   char          lBuff[ 64 ];
   SMBLoginInfo* lpInfo = _lookup_login_info ();

   /* Confirm which server we are about to log in to (tests that a freshly
    * added/edited server became the active target via g_Config.m_SMBIP).
    * smbman connects by direct TCP to IP:port, so show the port too. */
   sprintf (
    lBuff, "SMB: connecting %s:%d...", g_Config.m_SMBIP,
    ( lpInfo && lpInfo -> m_Port ) ? lpInfo -> m_Port : 445
   );
   GUI_Status ( lBuff );

   /* Synchronous: _smb_logon() sets g_SMBUnit / g_SMBError directly. Post the
    * SMB mount message either way -- GUIDevMenu_HandleMount ( lDevID == 6 )
    * surfaces the failure ( g_SMBUnit < 0 ) or adds the smb: device. */
   _smb_logon ();
   GUI_PostMessage ( GUI_MSG_MOUNT_BIT | GUI_MSG_SMB );

   retVal = GUIHResult_Handled;

  } else retVal = GUIDevMenu_HandleMount ( lpMenu, lDevID, anEvent );

 } else if ( anEvent & GUI_MSG_PAD_MASK )

  retVal = GUIDevMenu_HandlePad ( lpMenu, anEvent & 0xFFFF );

 return retVal;

}  /* end GUIDevMenu_HandleEvent */

static void GUIDevMenu_SetFocus ( GUIObject* apObj, int afSet ) {

 GUIDevMenu* lpMenu  = ( GUIDevMenu* )apObj;

 lpMenu -> m_pColor = ( afSet ? &(g_Config.m_BrowserABCIdx) : &(g_Config.m_BrowserIBCIdx) );

 GUIDevMenu_Redraw ( lpMenu );

}  /* end GUIDevMenu_SetFocus */

GUIObject* GUI_CreateDevMenu ( void ) {

 GUIDevMenu* retVal = ( GUIDevMenu* )calloc (  1, sizeof ( GUIDevMenu )  );

 retVal -> Render      = GUIDevMenu_Render;
 retVal -> HandleEvent = GUIDevMenu_HandleEvent;
 retVal -> SetFocus    = GUIDevMenu_SetFocus;
 retVal -> Cleanup     = GUIObject_Cleanup;
 retVal -> m_pDevList  = SMS_ListInit ();
 retVal -> m_pColor    = &g_Config.m_BrowserIBCIdx;

 return ( GUIObject* )retVal;

}  /* end GUI_CreateDevMenu */
