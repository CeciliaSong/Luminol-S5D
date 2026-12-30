#ifndef S5_UI_I18N_H
#define S5_UI_I18N_H

/* UI text is written in place as S5_L("English", "中文") (common/s5_str.h) and resolved here at draw
 * time from the camera's live OSD language, so the whole UI follows Setup > Language or cn_lang.s5p
 * on the next frame. Plain strings (file names, native-script language names) pass through. */

#include "common/s5_str.h"

static inline const char *s5_ui_tr(const char *s) { return s5_tr(s); }

static int s5_i18n_streq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return 0;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

#endif /* S5_UI_I18N_H */
