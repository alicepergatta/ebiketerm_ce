#pragma once
#include <stdint.h>

// Centralized lightweight i18n table for ebiketerm HMI / shared UI strings.
// Zero heap usage; add new keys at the end of ebt_str_id_t and keep table rows aligned.

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EBT_LANG_EN = 0,
    EBT_LANG_UA = 1,
    EBT_LANG_COUNT
} ebt_lang_t;

typedef enum {
    STR_SETTINGS = 0,
    STR_STATS,
    STR_VERSION,
    STR_DEV_MENU,
    STR_BACK,
    STR_EXIT,
    STR_ON,
    STR_OFF,
    STR_SOON,
    STR_OK,
    STR_ERROR,
    STR_START,
    STR_STOP,
    STR_RESET_TRIP,
    STR_YES,
    STR_NO,
    STR_PAS_FWD,
    STR_PAS_REV,
    STR_PAS_IDLE,
    STR_BLACKBOX,
    STR_BB_DURATION,
    STR_BB_RECORDING,
    STR_BB_IDLE,
    STR_BB_LIMIT_NOTE,
    STR_VESC_BIND,
    STR_VESC_ONLINE,
    STR_VESC_OFFLINE,
    STR_NO_LINK,
    STR_WIFI_STA,
    STR_KEEP_STA_BOOT,
    STR_COUNT
} ebt_str_id_t;

static const char *const k_ebt_i18n[STR_COUNT][EBT_LANG_COUNT] = {
    /* STR_SETTINGS      */ { "SETTINGS",          "НАЛАШТУВ."       },
    /* STR_STATS         */ { "STATS",             "СТАТИСТИКА"      },
    /* STR_VERSION       */ { "VERSION INFO",      "ВЕРСІЯ"          },
    /* STR_DEV_MENU      */ { "DEV (OWN RISK)",    "DEV (РИЗИК)"     },
    /* STR_BACK          */ { "< Back",            "< Назад"         },
    /* STR_EXIT          */ { "Exit",              "Вихід"           },
    /* STR_ON            */ { "ON",                "УВІМК"           },
    /* STR_OFF           */ { "OFF",               "ВИМК"            },
    /* STR_SOON          */ { "SOON",              "СКОРО"           },
    /* STR_OK            */ { "OK",                "ОК"              },
    /* STR_ERROR         */ { "ERROR",             "ПОМИЛКА"         },
    /* STR_START         */ { "START",             "СТАРТ"           },
    /* STR_STOP          */ { "STOP",              "СТОП"            },
    /* STR_RESET_TRIP    */ { "RESET TRIP",        "СКИНУТИ TRIP"    },
    /* STR_YES           */ { "YES",               "ТАК"             },
    /* STR_NO            */ { "NO",                "НІ"              },
    /* STR_PAS_FWD       */ { "FWD",               "ВПЕРЕД"          },
    /* STR_PAS_REV       */ { "REV",               "НАЗАД"           },
    /* STR_PAS_IDLE      */ { "IDLE",              "СТОЇТЬ"          },
    /* STR_BLACKBOX      */ { "Blackbox rec",      "Blackbox запис"  },
    /* STR_BB_DURATION   */ { "Duration",          "Тривалість"      },
    /* STR_BB_RECORDING  */ { "REC",               "ЗАПИС"           },
    /* STR_BB_IDLE       */ { "IDLE",              "ОЧІКУВ."         },
    /* STR_BB_LIMIT_NOTE */ { "max 10 min",        "макс 10 хв"      },
    /* STR_VESC_BIND     */ { "VESC bind",         "Прив'язка VESC"  },
    /* STR_VESC_ONLINE   */ { "ONLINE",            "НА ЗВ'ЯЗКУ"      },
    /* STR_VESC_OFFLINE  */ { "OFFLINE",           "НЕМАЄ ЗВ'ЯЗКУ"   },
    /* STR_NO_LINK       */ { "NO LINK",           "НЕМА ЛІНКУ"      },
    /* STR_WIFI_STA      */ { "Wi-Fi STA",         "Wi-Fi STA"       },
    /* STR_KEEP_STA_BOOT */ { "Keep STA boot",     "Зберігати STA"   },
};

static inline const char *ebt_tr(ebt_lang_t lang, ebt_str_id_t id) {
    if ((unsigned)id >= (unsigned)STR_COUNT) return "";
    if ((unsigned)lang >= (unsigned)EBT_LANG_COUNT) lang = EBT_LANG_EN;
    return k_ebt_i18n[id][lang];
}

#ifdef __cplusplus
}
#endif
