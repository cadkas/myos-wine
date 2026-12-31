/*
 *	file type mapping
 *	(HKEY_CLASSES_ROOT - Stuff)
 *
 * Copyright 1998, 1999, 2000 Juergen Schmied
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

#define COBJMACROS

#include "wine/debug.h"
#include "winerror.h"
#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "wingdi.h"
#include "winuser.h"

#include "shlobj.h"
#include "shell32_main.h"
#include "shlguid.h"
#include "shresdef.h"
#include "shlwapi.h"
#include "pidl.h"

WINE_DEFAULT_DEBUG_CHANNEL(shell);

#define MAX_EXTENSION_LENGTH MAX_PATH             /* MyOS (0368): names of classes, too: those of apps of the Store have 36 letters */

BOOL HCR_MapTypeToValueW(LPCWSTR szExtension, LPWSTR szFileType, LONG len, BOOL bPrependDot)
{	
	HKEY	hkey;
	WCHAR	szTemp[MAX_EXTENSION_LENGTH + 2];

	TRACE("%s %p\n", debugstr_w(szExtension), szFileType);

        /* added because we do not want to have double dots */
        if (szExtension[0] == '.')
          bPrependDot = FALSE;

	if (bPrependDot)
	  szTemp[0] = '.';

	lstrcpynW(szTemp + (bPrependDot?1:0), szExtension, MAX_EXTENSION_LENGTH);

	if (RegOpenKeyExW(HKEY_CLASSES_ROOT, szTemp, 0, KEY_READ, &hkey))
	{ 
	  return FALSE;
	}

	if (RegQueryValueW(hkey, NULL, szFileType, &len))
	{ 
	  RegCloseKey(hkey);
	  return FALSE;
	}

	RegCloseKey(hkey);

	TRACE("--UE;\n} %s\n", debugstr_w(szFileType));

	return TRUE;
}

BOOL HCR_MapTypeToValueA(LPCSTR szExtension, LPSTR szFileType, LONG len, BOOL bPrependDot)
{
	HKEY	hkey;
	char	szTemp[MAX_EXTENSION_LENGTH + 2];

	TRACE("%s %p\n", szExtension, szFileType);

        /* added because we do not want to have double dots */
        if (szExtension[0] == '.')
          bPrependDot = FALSE;

	if (bPrependDot)
	  szTemp[0] = '.';

	lstrcpynA(szTemp + (bPrependDot?1:0), szExtension, MAX_EXTENSION_LENGTH);

	if (RegOpenKeyExA(HKEY_CLASSES_ROOT, szTemp, 0, KEY_READ, &hkey))
	{ 
	  return FALSE;
	}

	if (RegQueryValueA(hkey, NULL, szFileType, &len))
	{ 
	  RegCloseKey(hkey);
	  return FALSE;
	}

	RegCloseKey(hkey);

	TRACE("--UE;\n} %s\n", szFileType);

	return TRUE;
}

BOOL HCR_GetDefaultVerbW( HKEY hkeyClass, LPCWSTR szVerb, LPWSTR szDest, DWORD len )
{
        WCHAR sTemp[MAX_PATH];
        LONG size;
        HKEY hkey;

	TRACE("%p %s %p\n", hkeyClass, debugstr_w(szVerb), szDest);

        if (szVerb && *szVerb)
        {
            lstrcpynW(szDest, szVerb, len);
            return TRUE;
        }

        size=len;
        *szDest='\0';
        if (!RegQueryValueW(hkeyClass, L"shell\\", szDest, &size) && *szDest)
        {
            /* The MSDN says to first try the default verb */
            lstrcpyW(sTemp, L"shell\\");
            lstrcatW(sTemp, szDest);
            lstrcatW(sTemp, L"\\command");
            if (!RegOpenKeyExW(hkeyClass, sTemp, 0, KEY_ENUMERATE_SUB_KEYS, &hkey))
            {
                RegCloseKey(hkey);
                TRACE("default verb=%s\n", debugstr_w(szDest));
                return TRUE;
            }
        }

        /* then fallback to 'open' */
        lstrcpyW(sTemp, L"shell\\open\\command");
        if (!RegOpenKeyExW(hkeyClass, sTemp, 0, KEY_ENUMERATE_SUB_KEYS, &hkey))
        {
            RegCloseKey(hkey);
            lstrcpynW(szDest, L"open", len);
            TRACE("default verb=open\n");
            return TRUE;
        }

        /* and then just use the first verb on Windows >= 2000 */
        if (!RegEnumKeyW(hkeyClass, 0, szDest, len) && *szDest)
        {
            TRACE("default verb=first verb=%s\n", debugstr_w(szDest));
            return TRUE;
        }

        TRACE("no default verb!\n");
	return FALSE;
}

BOOL HCR_GetExecuteCommandW( HKEY hkeyClass, LPCWSTR szClass, LPCWSTR szVerb, LPWSTR szDest, DWORD len )
{
	WCHAR sTempVerb[MAX_PATH];
	BOOL ret;

	TRACE("%p %s %s %p\n", hkeyClass, debugstr_w(szClass), debugstr_w(szVerb), szDest);

	if (szClass)
            RegOpenKeyExW(HKEY_CLASSES_ROOT, szClass, 0, KEY_READ, &hkeyClass);
        if (!hkeyClass)
            return FALSE;
        ret = FALSE;

        if (HCR_GetDefaultVerbW(hkeyClass, szVerb, sTempVerb, ARRAY_SIZE(sTempVerb)))
        {
            WCHAR sTemp[MAX_PATH];
            lstrcpyW(sTemp, L"shell\\");
            lstrcatW(sTemp, sTempVerb);
            lstrcatW(sTemp, L"\\command");
            ret = (ERROR_SUCCESS == SHGetValueW(hkeyClass, sTemp, NULL, NULL, szDest, &len));
        }
        if (szClass)
            RegCloseKey(hkeyClass);

	TRACE("-- %s\n", debugstr_w(szDest) );
	return ret;
}

/***************************************************************************************
*	HCR_GetDefaultIcon	[internal]
*
* Gets the icon for a filetype
*/
static BOOL HCR_RegOpenClassIDKey(REFIID riid, HKEY *hkey)
{
	char	xriid[50];
    sprintf( xriid, "CLSID\\{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
                 riid->Data1, riid->Data2, riid->Data3,
                 riid->Data4[0], riid->Data4[1], riid->Data4[2], riid->Data4[3],
                 riid->Data4[4], riid->Data4[5], riid->Data4[6], riid->Data4[7] );

 	TRACE("%s\n",xriid );

	return !RegOpenKeyExA(HKEY_CLASSES_ROOT, xriid, 0, KEY_READ, hkey);
}

static BOOL HCR_RegGetDefaultIconW(HKEY hkey, LPWSTR szDest, DWORD len, int* picon_idx)
{
    DWORD dwType, size = len * sizeof(WCHAR);
    WCHAR sTemp[MAX_PATH];
    WCHAR sNum[12];

    if (!RegQueryValueExW(hkey, NULL, 0, &dwType, (LPBYTE)szDest, &size))
    {
      if (dwType == REG_EXPAND_SZ)
      {
        ExpandEnvironmentStringsW(szDest, sTemp, MAX_PATH);
        lstrcpynW(szDest, sTemp, len);
      }
      if (ParseFieldW (szDest, 2, sNum, ARRAY_SIZE(sNum)))
          *picon_idx = wcstol(sNum, NULL, 10);
      else
          *picon_idx=0; /* sometimes the icon number is missing */
      ParseFieldW (szDest, 1, szDest, len);
          PathUnquoteSpacesW(szDest);
      return TRUE;
    }
    return FALSE;
}

static BOOL HCR_RegGetDefaultIconA(HKEY hkey, LPSTR szDest, DWORD len, int* picon_idx)
{
	DWORD dwType;
	char sTemp[MAX_PATH];
	char  sNum[12];

	if (!RegQueryValueExA(hkey, NULL, 0, &dwType, (LPBYTE)szDest, &len))
	{
          if (dwType == REG_EXPAND_SZ)
	  {
	    ExpandEnvironmentStringsA(szDest, sTemp, MAX_PATH);
	    lstrcpynA(szDest, sTemp, len);
	  }
	  if (ParseFieldA (szDest, 2, sNum, ARRAY_SIZE(sNum)))
             *picon_idx=atoi(sNum);
          else
             *picon_idx=0; /* sometimes the icon number is missing */
	  ParseFieldA (szDest, 1, szDest, len);
          PathUnquoteSpacesA(szDest);
	  return TRUE;
	}
	return FALSE;
}

BOOL HCR_GetDefaultIconW(LPCWSTR szClass, LPWSTR szDest, DWORD len, int* picon_idx)
{
	HKEY	hkey;
	WCHAR	sTemp[MAX_PATH];
	BOOL	ret = FALSE;

	TRACE("%s\n",debugstr_w(szClass) );

	lstrcpynW(sTemp, szClass, MAX_PATH);
	lstrcatW(sTemp, L"\\DefaultIcon");

	if (!RegOpenKeyExW(HKEY_CLASSES_ROOT, sTemp, 0, KEY_READ, &hkey))
	{
	  ret = HCR_RegGetDefaultIconW(hkey, szDest, len, picon_idx);
	  RegCloseKey(hkey);
	}

        if(ret)
            TRACE("-- %s %i\n", debugstr_w(szDest), *picon_idx);
        else
            TRACE("-- not found\n");

	return ret;
}

BOOL HCR_GetDefaultIconA(LPCSTR szClass, LPSTR szDest, DWORD len, int* picon_idx)
{
	HKEY	hkey;
	char	sTemp[MAX_PATH];
	BOOL	ret = FALSE;

	TRACE("%s\n",szClass );

	sprintf(sTemp, "%s\\DefaultIcon",szClass);

	if (!RegOpenKeyExA(HKEY_CLASSES_ROOT, sTemp, 0, KEY_READ, &hkey))
	{
	  ret = HCR_RegGetDefaultIconA(hkey, szDest, len, picon_idx);
	  RegCloseKey(hkey);
	}

	if (ret)
	  TRACE("-- %s %i\n", szDest, *picon_idx);
	else
	  TRACE("-- not found\n");

	return ret;
}

/***************************************************************************************
*	HCR_GetUsualIconW	[internal]
*
* MyOS (0368): the picture of a kind of files, by its extension, when nobody has registered one.  Windows has these in its registry; the numbers are those of its libraries.
*/
BOOL HCR_GetUsualIconW( const WCHAR *path, WCHAR *file, DWORD len, int *index )
{
    static const struct { const WCHAR *lib; int index; const WCHAR *ext; } kinds[] =
    {
        { L"shell32.dll", -3, L".exe.com.scr." },
        { L"imageres.dll", -67, L".dll.sys.ocx.drv.cpl.ax.efi.mui." },
        { L"imageres.dll", -68, L".bat.cmd.ps1.psm1.vbs.vbe.js.jse.wsf." },
        { L"imageres.dll", -69, L".ini.inf.cfg.conf.reg." },
        { L"imageres.dll", -102, L".txt.log.xml.md.csv.json." },
        { L"shell32.dll", -2, L".rtf.wri." },
        { L"imageres.dll", -72, L".bmp.dib.jpg.jpeg.jpe.gif.png.tif.tiff.webp.heic.avif.svg.wmf.emf." },
        { L"imageres.dll", -22, L".wav.mp3.wma.mid.midi.aac.flac.m4a.ogg.opus.aif.aiff.au." },
        { L"imageres.dll", -23, L".avi.mpg.mpeg.mp4.m4v.mkv.wmv.mov.webm.ts.m2ts.flv.3gp." },
        { L"imageres.dll", -174, L".zip.cab.7z.rar.tar.gz.tgz.bz2.xz.zst." },
        { L"imageres.dll", -5205, L".iso.img." },
        { L"imageres.dll", -32, L".vhd.vhdx." },
        { L"imageres.dll", -5316, L".htm.html.mht.mhtml.xhtml." },
        { L"shell32.dll", -14, L".url.website." },
        { L"shell32.dll", -24, L".chm.hlp." },
        { L"shell32.dll", -156, L".ttf.otf.ttc.fon." },
    };
    const WCHAR *ext = PathFindExtensionW( path ), *p;
    const size_t n = wcslen( ext );
    unsigned int i;

    if (n < 2 || n > 12) return FALSE;
    for (i = 0; i < ARRAY_SIZE(kinds); i++)
        for (p = kinds[i].ext; p[1]; p = wcschr( p + 1, '.' ))
            if (!wcsnicmp( p, ext, n ) && p[n] == '.')
            {
                WCHAR dir[MAX_PATH];

                GetSystemDirectoryW( dir, ARRAY_SIZE(dir) );
                if (wcslen( dir ) + wcslen( kinds[i].lib ) + 2 > len) return FALSE;
                swprintf( file, len, L"%s\\%s", dir, kinds[i].lib );
                *index = kinds[i].index;
                return TRUE;
            }
    return FALSE;
}

/***************************************************************************************
*	HCR_GetTypeNameW	[internal]
*
* MyOS (0368): what a file is called in lists, in the language of the user (measured on Windows 11: build/apptest/apps/shtypes.c, shnames.c).
* folder: 0 a file, 1 a folder, 2 one of the shell's own (the computer, the network ..), 3 a hard disk
*/
void HCR_GetTypeNameW( const WCHAR *path, int folder, WCHAR *name, int len )
{
    static const struct { WORD lang; const WCHAR *folder, *file, *kind, *system, *disk; } words[] =
    {
        { LANG_ENGLISH, L"File folder", L"File", L"%s File", L"System Folder", L"Local Disk" },
        { LANG_GERMAN, L"Dateiordner", L"Datei", L"%s-Datei", L"Systemordner", L"Lokaler Datentr\u00e4ger" },
        { LANG_FRENCH, L"Dossier de fichiers", L"Fichier", L"Fichier %s", L"Dossier syst\u00e8me", L"Disque local" },
        { LANG_SPANISH, L"Carpeta de archivos", L"Archivo", L"Archivo %s", L"Carpeta del sistema", L"Disco local" },
        { LANG_ITALIAN, L"Cartella di file", L"File", L"File %s", L"Cartella di sistema", L"Disco locale" },
        { LANG_PORTUGUESE, L"Pasta de arquivos", L"Arquivo", L"Arquivo %s", L"Pasta do sistema", L"Disco Local" },
        { LANG_DUTCH, L"Bestandsmap", L"Bestand", L"%s-bestand", L"Systeemmap", L"Lokaal station" },
        { LANG_POLISH, L"Folder plik\u00f3w", L"Plik", L"Plik %s", L"Folder systemowy", L"Dysk lokalny" },
        { LANG_CZECH, L"Slo\u017eka soubor\u016f", L"Soubor", L"Soubor %s", L"Syst\u00e9mov\u00e1 slo\u017eka", L"M\u00edstn\u00ed disk" },
        { LANG_TURKISH, L"Dosya klas\u00f6r\u00fc", L"Dosya", L"%s Dosyas\u0131", L"Sistem Klas\u00f6r\u00fc", L"Yerel Disk" },
        { LANG_RUSSIAN, L"\u041f\u0430\u043f\u043a\u0430 \u0441 \u0444\u0430\u0439\u043b\u0430\u043c\u0438", L"\u0424\u0430\u0439\u043b", L"\u0424\u0430\u0439\u043b \"%s\"", L"\u0421\u0438\u0441\u0442\u0435\u043c\u043d\u0430\u044f \u043f\u0430\u043f\u043a\u0430", L"\u041b\u043e\u043a\u0430\u043b\u044c\u043d\u044b\u0439 \u0434\u0438\u0441\u043a" },
    };
    /* the kinds of Windows itself (shkinds.c); Wine's entries for them are in English.  They count as long as no program has
     * taken over the extension; an app of the Store that has (the editor of Windows) means the same kind, and its entry knows one language only. */
    static const struct { const WCHAR *ext, *class, *name[ARRAY_SIZE(words)]; } own[] =
    {
        { L"exe", L"exefile", { L"Application", L"Anwendung", L"Application", L"Aplicaci\u00f3n", L"Applicazione", L"Aplicativo", L"Toepassing", L"Aplikacja", L"Aplikace", L"Uygulama", L"\u041f\u0440\u0438\u043b\u043e\u0436\u0435\u043d\u0438\u0435" } },
        { L"com", L"comfile", { L"MS-DOS Application", L"MS-DOS-Anwendung", L"Application MS-DOS", L"Aplicaci\u00f3n MS-DOS", L"Applicazione MS-DOS", L"Aplicativo do MS-DOS", L"MS-DOS-toepassing", L"Aplikacja MS-DOS", L"Aplikace syst\u00e9mu MS-DOS", L"MS-DOS Uygulamas\u0131", L"\u041f\u0440\u0438\u043b\u043e\u0436\u0435\u043d\u0438\u0435 MS-DOS" } },
        { L"scr", L"scrfile", { L"Screen saver", L"Bildschirmschoner", L"\u00c9cran de veille", L"Protector de pantalla", L"Screen saver", L"Prote\u00e7\u00e3o de tela", L"Schermbeveiliging", L"Wygaszacz ekranu", L"Spo\u0159i\u010d obrazovky", L"Ekran koruyucu", L"\u042d\u043a\u0440\u0430\u043d\u043d\u0430\u044f \u0437\u0430\u0441\u0442\u0430\u0432\u043a\u0430" } },
        { L"dll", L"dllfile", { L"Application extension", L"Anwendungserweiterung", L"Extension de l'application", L"Extensi\u00f3n de la aplicaci\u00f3n", L"Estensione dell'applicazione", L"Extens\u00e3o de aplicativo", L"Toepassingsuitbreiding", L"Rozszerzenie aplikacji", L"Roz\u0161\u00ed\u0159en\u00ed aplikace", L"Uygulama uzant\u0131s\u0131", L"\u0420\u0430\u0441\u0448\u0438\u0440\u0435\u043d\u0438\u0435 \u043f\u0440\u0438\u043b\u043e\u0436\u0435\u043d\u0438\u044f" } },
        { L"ocx", L"ocxfile", { L"ActiveX control", L"ActiveX-Steuerelement", L"Contr\u00f4le ActiveX", L"Control ActiveX", L"Controllo ActiveX", L"Controle ActiveX", L"ActiveX-besturingselement", L"Formant ActiveX", L"Ovl\u00e1dac\u00ed prvek ActiveX", L"ActiveX denetimi", L"\u042d\u043b\u0435\u043c\u0435\u043d\u0442 ActiveX" } },
        { L"cpl", L"cplfile", { L"Control panel item", L"Systemsteuerungselement", L"\u00c9l\u00e9ment du Panneau de configuration", L"Elemento del Panel de control", L"Elemento del Pannello di controllo", L"Item do painel de controle", L"Configuratieschermonderdeel", L"Element Panelu sterowania", L"Polo\u017eka Ovl\u00e1dac\u00edch panel\u016f", L"Denetim masas\u0131 \u00f6\u011fesi", L"\u042d\u043b\u0435\u043c\u0435\u043d\u0442 \u043f\u0430\u043d\u0435\u043b\u0438 \u0443\u043f\u0440\u0430\u0432\u043b\u0435\u043d\u0438\u044f" } },
        { L"sys", L"sysfile", { L"System file", L"Systemdatei", L"Fichier syst\u00e8me", L"Archivo de sistema", L"File di sistema", L"Arquivo do sistema", L"Systeembestand", L"Plik systemowy", L"Syst\u00e9mov\u00fd soubor", L"Sistem dosyas\u0131", L"\u0421\u0438\u0441\u0442\u0435\u043c\u043d\u044b\u0439 \u0444\u0430\u0439\u043b" } },
        { L"drv", L"drvfile", { L"Device driver", L"Ger\u00e4tetreiber", L"Pilote de p\u00e9riph\u00e9rique", L"Controlador de dispositivo", L"Driver di dispositivo", L"Driver de dispositivo", L"Apparaatstuurprogramma", L"Sterownik urz\u0105dzenia", L"Ovlada\u010d za\u0159\u00edzen\u00ed", L"Ayg\u0131t s\u00fcr\u00fcc\u00fcs\u00fc", L"\u0414\u0440\u0430\u0439\u0432\u0435\u0440 \u0443\u0441\u0442\u0440\u043e\u0439\u0441\u0442\u0432\u0430" } },
        { L"lnk", L"lnkfile", { L"Shortcut", L"Verkn\u00fcpfung", L"Raccourci", L"Acceso directo", L"Collegamento", L"Atalho", L"Snelkoppeling", L"Skr\u00f3t", L"Z\u00e1stupce", L"K\u0131sayol", L"\u042f\u0440\u043b\u044b\u043a" } },
        { L"url", L"InternetShortcut", { L"Internet Shortcut", L"Internetverkn\u00fcpfung", L"Raccourci Internet", L"Acceso directo a Internet", L"Collegamento Internet", L"Atalho da Internet", L"Internetsnelkoppeling", L"Skr\u00f3t internetowy", L"Internetov\u00fd z\u00e1stupce", L"\u0130nternet K\u0131sayolu", L"\u042f\u0440\u043b\u044b\u043a \u0418\u043d\u0442\u0435\u0440\u043d\u0435\u0442\u0430" } },
        { L"txt", L"txtfile", { L"Text Document", L"Textdokument", L"Document texte", L"Documento de texto", L"Documento di testo", L"Documento de Texto", L"Tekstdocument", L"Dokument tekstowy", L"Textov\u00fd dokument", L"Metin Belgesi", L"\u0422\u0435\u043a\u0441\u0442\u043e\u0432\u044b\u0439 \u0434\u043e\u043a\u0443\u043c\u0435\u043d\u0442" } },
        { L"ini", L"inifile", { L"Configuration settings", L"Konfigurationseinstellungen", L"Param\u00e8tres de configuration", L"Opciones de configuraci\u00f3n", L"Impostazioni di configurazione", L"Par\u00e2metros de configura\u00e7\u00e3o", L"Configuratie-instellingen", L"Ustawienia konfiguracji", L"Nastaven\u00ed konfigurace", L"Yap\u0131land\u0131rma ayarlar\u0131", L"\u041f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u044b \u043a\u043e\u043d\u0444\u0438\u0433\u0443\u0440\u0430\u0446\u0438\u0438" } },
        { L"inf", L"inffile", { L"Setup Information", L"Setupinformationen", L"Informations de configuration", L"Informaci\u00f3n sobre la instalaci\u00f3n", L"Informazioni di installazione", L"Informa\u00e7\u00f5es de Instala\u00e7\u00e3o", L"Installatiegegevens", L"Informacje o instalacji", L"Informace o instalaci", L"Kurulum bilgileri", L"\u0421\u0432\u0435\u0434\u0435\u043d\u0438\u044f \u0434\u043b\u044f \u0443\u0441\u0442\u0430\u043d\u043e\u0432\u043a\u0438" } },
        { L"reg", L"regfile", { L"Registration Entries", L"Registrierungseintr\u00e4ge", L"Inscriptions dans le Registre", L"Entradas de registro", L"Voci di registrazione", L"Entradas de Registro", L"Registervermeldingen", L"Wpisy rejestru", L"Polo\u017eky registru", L"Kay\u0131t Girdileri", L"\u0424\u0430\u0439\u043b \u0440\u0435\u0435\u0441\u0442\u0440\u0430" } },
        { L"bat", L"batfile", { L"Windows Batch File", L"Windows-Batchdatei", L"Fichier de commandes Windows", L"Archivo por lotes de Windows", L"File batch Windows", L"Arquivo em Lotes do Windows", L"Windows-batchbestand", L"Plik wsadowy Windows", L"D\u00e1vkov\u00fd soubor Windows", L"Windows Toplu \u0130\u015f Dosyas\u0131", L"\u041f\u0430\u043a\u0435\u0442\u043d\u044b\u0439 \u0444\u0430\u0439\u043b Windows" } },
        { L"cmd", L"cmdfile", { L"Windows Command Script", L"Windows-Befehlsskript", L"Script de commande Windows", L"Script de comandos de Windows", L"Script comandi Windows", L"Script de Comandos do Windows", L"Windows-opdrachtscript", L"Skrypt polece\u0144 Windows", L"P\u0159\u00edkazov\u00fd skript Windows", L"Windows Komut Beti\u011fi", L"\u0421\u0446\u0435\u043d\u0430\u0440\u0438\u0439 Windows" } },
        { L"msi", L"Msi.Package", { L"Windows Installer Package", L"Windows Installer-Paket", L"Package Windows Installer", L"Paquete de Windows Installer", L"Pacchetto di Windows Installer", L"Pacote do Windows Installer", L"Windows Installer-pakket", L"Pakiet Instalatora Windows", L"Bal\u00ed\u010dek Instala\u010dn\u00ed slu\u017eby syst\u00e9mu Windows", L"Windows Installer Paketi", L"\u041f\u0430\u043a\u0435\u0442 \u0443\u0441\u0442\u0430\u043d\u043e\u0432\u0449\u0438\u043a\u0430 Windows" } },
        { L"msp", L"Msi.Patch", { L"Windows Installer Patch", L"Windows Installer-Patch", L"Correctif Windows Installer", L"Revisi\u00f3n de Windows Installer", L"Patch di Windows Installer", L"Patch do Windows Installer", L"Windows Installer-patch", L"Poprawka Instalatora Windows", L"Oprava Instala\u010dn\u00ed slu\u017eby syst\u00e9mu Windows", L"Windows Installer D\u00fczeltme Eki", L"\u0418\u0441\u043f\u0440\u0430\u0432\u043b\u0435\u043d\u0438\u0435 \u0443\u0441\u0442\u0430\u043d\u043e\u0432\u0449\u0438\u043a\u0430 Windows" } },
        { L"ttf", L"ttffile", { L"TrueType font file", L"TrueType-Schriftartendatei", L"Fichier de police TrueType", L"Archivo de fuente TrueType", L"File del tipo di carattere TrueType", L"Arquivo de fonte TrueType", L"TrueType-lettertypebestand", L"Plik czcionki TrueType", L"Soubor p\u00edsma TrueType", L"TrueType yaz\u0131 tipi dosyas\u0131", L"\u0424\u0430\u0439\u043b \u0448\u0440\u0438\u0444\u0442\u0430 TrueType" } },
        { L"otf", L"otffile", { L"OpenType font file", L"OpenType-Schriftartendatei", L"Fichier de police OpenType", L"Archivo de fuente OpenType", L"File del tipo di carattere OpenType", L"Arquivo de fonte OpenType", L"OpenType-lettertypebestand", L"Plik czcionki OpenType", L"Soubor p\u00edsma OpenType", L"OpenType yaz\u0131 tipi dosyas\u0131", L"\u0424\u0430\u0439\u043b \u0448\u0440\u0438\u0444\u0442\u0430 OpenType" } },
        { L"fon", L"fonfile", { L"Font file", L"Schriftartendatei", L"Fichier de police", L"Archivo de fuente", L"File del tipo di carattere", L"Arquivo de fonte", L"Lettertypebestand", L"Plik czcionki", L"Soubor p\u00edsma", L"Yaz\u0131 tipi dosyas\u0131", L"\u0424\u0430\u0439\u043b \u0448\u0440\u0438\u0444\u0442\u0430" } },
        { L"hlp", L"hlpfile", { L"Help file", L"Hilfedatei", L"Fichier d'aide", L"Archivo de ayuda", L"File della Guida", L"Arquivo de Ajuda", L"Help-bestand", L"Plik Pomocy", L"Soubor n\u00e1pov\u011bdy", L"Yard\u0131m dosyas\u0131", L"\u0424\u0430\u0439\u043b \u0441\u043f\u0440\u0430\u0432\u043a\u0438" } },
        { L"chm", L"chm.file", { L"Compiled HTML Help file", L"Kompilierte HTML-Hilfedatei", L"Fichier d'aide HTML compil\u00e9", L"Archivo de Ayuda HTML compilado", L"File della Guida HTML compilato", L"Arquivo de Ajuda em HTML compilado", L"Gecompileerd HTML Help-bestand", L"Skompilowany plik Pomocy HTML", L"Soubor kompilovan\u00e9 n\u00e1pov\u011bdy HTML", L"Derlenmi\u015f HTML Yard\u0131m dosyas\u0131", L"\u0421\u043a\u043e\u043c\u043f\u0438\u043b\u0438\u0440\u043e\u0432\u0430\u043d\u043d\u044b\u0439 \u0444\u0430\u0439\u043b \u0441\u043f\u0440\u0430\u0432\u043a\u0438 HTML" } },
    };
    const WORD lang = PRIMARYLANGID( GetUserDefaultUILanguage() );
    const WCHAR *ext = PathFindExtensionW( path );
    WCHAR class[MAX_PATH], text[MAX_PATH];
    unsigned int i, j;

    for (i = ARRAY_SIZE(words) - 1; i && words[i].lang != lang; i--) ;
    if (folder || !ext[0] || !ext[1])
    {
        lstrcpynW( name, folder == 3 ? words[i].disk : folder == 2 ? words[i].system : folder ? words[i].folder : words[i].file, len );
        return;
    }
    if (!HCR_MapTypeToValueW( ext, class, sizeof(class), TRUE )) class[0] = 0;
    for (j = 0; j < ARRAY_SIZE(own); j++)
        if (!wcsicmp( ext + 1, own[j].ext ) && (!class[0] || !wcsicmp( class, own[j].class ) || !wcsncmp( class, L"AppX", 4 )))
        {
            lstrcpynW( name, own[j].name[i], len );
            return;
        }
    if (class[0] && HCR_MapTypeToValueW( class, text, sizeof(text), FALSE ) && text[0])
    {
        lstrcpynW( name, text, len );
        return;
    }
    lstrcpynW( class, ext + 1, len - 12 );
    CharUpperW( class );
    swprintf( name, len, words[i].kind, class );
}

/***************************************************************************************
*	HCR_GetClassName	[internal]
*
* Gets the name of a registered class
*/

/* MyOS (0368): what the computer, the network and the printers are called since Windows 8 (build/apptest/apps/shnames.c); Wine's entries still have the names of Windows XP, two of them in English only */
static BOOL usual_name( REFIID riid, WCHAR *name, DWORD len )
{
    static const GUID network = {0x208d2c60, 0x3aea, 0x1069, {0xa2, 0xd7, 0x08, 0x00, 0x2b, 0x30, 0x30, 0x9d}}, printers = {0x2227a280, 0x3aea, 0x1069, {0xa2, 0xde, 0x08, 0x00, 0x2b, 0x30, 0x30, 0x9d}};
    static const struct { WORD lang; const WCHAR *computer, *network, *printers; } words[] =
    {
        { LANG_ENGLISH, L"This PC", L"Network", L"Printers" },
        { LANG_GERMAN, L"Dieser PC", L"Netzwerk", L"Drucker" },
        { LANG_FRENCH, L"Ce PC", L"R\u00e9seau", L"Imprimantes" },
        { LANG_SPANISH, L"Este equipo", L"Red", L"Impresoras" },
        { LANG_ITALIAN, L"Questo PC", L"Rete", L"Stampanti" },
        { LANG_PORTUGUESE, L"Este Computador", L"Rede", L"Impressoras" },
        { LANG_DUTCH, L"Deze pc", L"Netwerk", L"Printers" },
        { LANG_POLISH, L"Ten komputer", L"Sie\u0107", L"Drukarki" },
        { LANG_CZECH, L"Tento po\u010d\u00edta\u010d", L"S\u00ed\u0165", L"Tisk\u00e1rny" },
        { LANG_TURKISH, L"Bu bilgisayar", L"A\u011f", L"Yaz\u0131c\u0131lar" },
        { LANG_RUSSIAN, L"\u042d\u0442\u043e\u0442 \u043a\u043e\u043c\u043f\u044c\u044e\u0442\u0435\u0440", L"\u0421\u0435\u0442\u044c", L"\u041f\u0440\u0438\u043d\u0442\u0435\u0440\u044b" },
    };
    const WORD lang = PRIMARYLANGID( GetUserDefaultUILanguage() );
    unsigned int i;

    for (i = ARRAY_SIZE(words) - 1; i && words[i].lang != lang; i--) ;
    if (IsEqualIID(riid, &CLSID_MyComputer)) lstrcpynW( name, words[i].computer, len );
    else if (IsEqualIID(riid, &network)) lstrcpynW( name, words[i].network, len );
    else if (IsEqualIID(riid, &printers)) lstrcpynW( name, words[i].printers, len );
    else return FALSE;
    return TRUE;
}

BOOL HCR_GetClassNameW(REFIID riid, LPWSTR szDest, DWORD len)
{	
	HKEY	hkey;
	BOOL ret = FALSE;
	DWORD buflen = len * sizeof(WCHAR);

	if (usual_name(riid, szDest, len)) return TRUE;
 	szDest[0] = 0;
	if (HCR_RegOpenClassIDKey(riid, &hkey))
	{
          if (!RegLoadMUIStringW(hkey, L"LocalizedString", szDest, buflen, NULL, 0, NULL) ||
              !RegQueryValueExW(hkey, L"", 0, NULL, (LPBYTE)szDest, &buflen))
          {
	    ret = TRUE;
	  }
	  RegCloseKey(hkey);
	}

	if (!ret || !szDest[0])
	{
	  if(IsEqualIID(riid, &CLSID_ShellDesktop))
	  {
	    if (LoadStringW(shell32_hInstance, IDS_DESKTOP, szDest, len))
	      ret = TRUE;
	  }
	  else if (IsEqualIID(riid, &CLSID_MyComputer))
	  {
	    if(LoadStringW(shell32_hInstance, IDS_MYCOMPUTER, szDest, len))
	      ret = TRUE;
	  }
	}
	TRACE("-- %s\n", debugstr_w(szDest));
	return ret;
}

BOOL HCR_GetClassNameA(REFIID riid, LPSTR szDest, DWORD len)
{	HKEY	hkey;
	BOOL ret = FALSE;
	DWORD buflen = len;

	szDest[0] = 0;
	if (HCR_RegOpenClassIDKey(riid, &hkey))
	{
          if (!RegLoadMUIStringA(hkey,"LocalizedString",szDest,len,NULL,0,NULL) ||
              !RegQueryValueExA(hkey,"",0,NULL,(LPBYTE)szDest,&len))
          {
	    ret = TRUE;
	  }
	  RegCloseKey(hkey);
	}

	if (!ret || !szDest[0])
	{
	  if(IsEqualIID(riid, &CLSID_ShellDesktop))
	  {
	    if (LoadStringA(shell32_hInstance, IDS_DESKTOP, szDest, buflen))
	      ret = TRUE;
	  }
	  else if (IsEqualIID(riid, &CLSID_MyComputer))
	  {
	    if(LoadStringA(shell32_hInstance, IDS_MYCOMPUTER, szDest, buflen))
	      ret = TRUE;
	  }
	}

	TRACE("-- (%s)\n", szDest);

	return ret;
}

/******************************************************************************
 * HCR_GetFolderAttributes [Internal]
 *
 * Query the registry for a shell folders' attributes
 *
 * PARAMS
 *  pidlFolder    [I]  A simple pidl of type PT_GUID. 
 *  pdwAttributes [IO] In: Attributes to be queried, OUT: Resulting attributes.
 *
 * RETURNS
 *  TRUE:  Found information for the attributes in the registry
 *  FALSE: No attribute information found
 *
 * NOTES
 *  If queried for an attribute, which is set in the CallForAttributes registry
 *  value, the function binds to the shellfolder objects and queries it.
 */
BOOL HCR_GetFolderAttributes(LPCITEMIDLIST pidlFolder, LPDWORD pdwAttributes)
{
    HKEY hSFKey;
    LPOLESTR pwszCLSID;
    LONG lResult;
    DWORD dwTemp, dwLen;
    WCHAR wszShellFolderKey[] = L"CLSID\\{00021400-0000-0000-C000-000000000046}\\ShellFolder";

    TRACE("(pidlFolder=%p, pdwAttributes=%p)\n", pidlFolder, pdwAttributes);
       
    if (!_ILIsPidlSimple(pidlFolder)) { 
        static BOOL firstHit = TRUE;
        if (firstHit) {
            ERR("should be called for simple PIDL's only!\n");
            firstHit = FALSE;
        }
        return FALSE;
    }
    
    if (!_ILIsDesktop(pidlFolder)) {
        if (FAILED(StringFromCLSID(_ILGetGUIDPointer(pidlFolder), &pwszCLSID))) return FALSE;
        memcpy(&wszShellFolderKey[6], pwszCLSID, 38 * sizeof(WCHAR));
        CoTaskMemFree(pwszCLSID);
    }
    
    lResult = RegOpenKeyExW(HKEY_CLASSES_ROOT, wszShellFolderKey, 0, KEY_READ, &hSFKey);
    if (lResult != ERROR_SUCCESS) return FALSE;
    
    dwLen = sizeof(DWORD);
    lResult = RegQueryValueExW(hSFKey, L"CallForAttributes", 0, NULL, (LPBYTE)&dwTemp, &dwLen);
    if ((lResult == ERROR_SUCCESS) && (dwTemp & *pdwAttributes)) {
        LPSHELLFOLDER psfDesktop, psfFolder;
        HRESULT hr;

        RegCloseKey(hSFKey);
        hr = SHGetDesktopFolder(&psfDesktop);
        if (SUCCEEDED(hr)) {
            hr = IShellFolder_BindToObject(psfDesktop, pidlFolder, NULL, &IID_IShellFolder, 
                                           (LPVOID*)&psfFolder);
            if (SUCCEEDED(hr)) { 
                hr = IShellFolder_GetAttributesOf(psfFolder, 0, NULL, pdwAttributes);
                IShellFolder_Release(psfFolder);
            }
            IShellFolder_Release(psfDesktop);
        }
        if (FAILED(hr)) return FALSE;
    } else {
        lResult = RegQueryValueExW(hSFKey, L"Attributes", 0, NULL, (LPBYTE)&dwTemp, &dwLen);
        RegCloseKey(hSFKey);
        if (lResult == ERROR_SUCCESS) {
            *pdwAttributes &= dwTemp;
        } else {
            return FALSE;
        }
    }

    TRACE("-- *pdwAttributes == 0x%08lx\n", *pdwAttributes);

    return TRUE;
}
