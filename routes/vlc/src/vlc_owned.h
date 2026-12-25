/*
 * vlc_owned.h: what VLC made goes back to VLC. Each C library of Windows refuses another one's memory; VLC 3 uses msvcrt, a module may
 * have been built with ucrt. Elsewhere a process has one C library, VLC's and ours.
 *   VlcText  a text option of VLC's as our own copy (free() is right for it), NULL when there is none or it is empty. Never
 *            var_InheritString or its like: the module would free VLC's text, and VLC's header frees an empty one by itself. They do not
 *            compile behind this header.
 *   VlcFormat  a video format given to VLC in its own one: the palette of a format is a block of whoever copied it (video_format_Copy,
 *            video_format_Clean), so VLC keeps the one it has.
 *   VlcFree  the picture_t of picture_NewFromResource at its end (pf_destroy), and any other memory VLC handed out.
 *
 * Licence: GPL-3.0-or-later.
 */
#ifndef PUSHMPC_VLC_OWNED_H
#define PUSHMPC_VLC_OWNED_H
#include <stdlib.h>
#include <string.h>
#include <vlc_common.h>
#include <vlc_variables.h>
#include <vlc_es.h>
#ifdef _WIN32
# ifdef __cplusplus
extern "C"
# endif
void libvlc_free(void *p);   /* VLC's own call for a user with another C library (libvlccore has none) */
static inline void VlcFree(void *p) { libvlc_free(p); }
#else
static inline void VlcFree(void *p) { free(p); }   /* no libvlc here: a program that embeds VLC need not show it to a module */
#endif
static inline char *VlcText(vlc_object_t *o, const char *name)
{
    vlc_value_t v;
    if (var_Inherit(o, name, VLC_VAR_STRING, &v) != VLC_SUCCESS || !v.psz_string) return NULL;
    char *own = *v.psz_string ? strdup(v.psz_string) : NULL;
    VlcFree(v.psz_string);
    return own;
}
#define VlcText(o, name) VlcText(VLC_OBJECT(o), name)
static inline void VlcFormat(video_format_t *vlcs, const video_format_t *as)
{
    video_palette_t *const palette = vlcs->p_palette;
    *vlcs = *as;
    vlcs->p_palette = palette;
}
#undef var_InheritString
#undef var_GetString
#undef var_GetNonEmptyString
#undef var_CreateGetString
#undef var_CreateGetNonEmptyString
#undef var_CreateGetStringCommand
#undef var_CreateGetNonEmptyStringCommand
#define var_InheritString(...) VLC_OWNS_THAT_TEXT_take_VlcText
#define var_GetString(...) VLC_OWNS_THAT_TEXT_take_VlcText
#define var_GetNonEmptyString(...) VLC_OWNS_THAT_TEXT_take_VlcText
#define var_CreateGetString(...) VLC_OWNS_THAT_TEXT_take_VlcText
#define var_CreateGetNonEmptyString(...) VLC_OWNS_THAT_TEXT_take_VlcText
#define var_CreateGetStringCommand(...) VLC_OWNS_THAT_TEXT_take_VlcText
#define var_CreateGetNonEmptyStringCommand(...) VLC_OWNS_THAT_TEXT_take_VlcText
#endif
