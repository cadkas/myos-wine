/*
 * ftmodule.h - MyOS minimal FreeType module list
 *
 * TrueType + anti-aliased rendering.  FREETYPE.DLL of the Windows programs (MYOS_FT_FULL, wine/Makefile) also opens OpenType
 * fonts with PostScript outlines (CFF: many web fonts and Asian ones, *.otf) and draws without smoothing.
 */

FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
#ifdef MYOS_FT_FULL
FT_USE_MODULE( FT_Driver_ClassRec, cff_driver_class )
FT_USE_MODULE( FT_Module_Class, psaux_module_class )
FT_USE_MODULE( FT_Module_Class, pshinter_module_class )
#endif
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
#ifdef MYOS_FT_FULL
FT_USE_MODULE( FT_Renderer_Class, ft_raster1_renderer_class )
#endif
FT_USE_MODULE( FT_Driver_ClassRec, winfnt_driver_class )

/* EOF */
