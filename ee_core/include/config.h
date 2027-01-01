#ifndef __CONFIG_H
#define __CONFIG_H

// Enum for the different types of config files. Game-specific config files (<game ID>.cfg) will always have an ID of 0.
enum CONFIG_INDEX {
    CONFIG_INDEX_OPL = 0,
    CONFIG_INDEX_LAST,
    CONFIG_INDEX_APPS,
    CONFIG_INDEX_NETWORK,
    CONFIG_INDEX_GAME,

    CONFIG_INDEX_COUNT
};

// Config type bits
#define CONFIG_OPL     (1 << CONFIG_INDEX_OPL)
#define CONFIG_LAST    (1 << CONFIG_INDEX_LAST)
#define CONFIG_APPS    (1 << CONFIG_INDEX_APPS)
#define CONFIG_NETWORK (1 << CONFIG_INDEX_NETWORK)
#define CONFIG_GAME    (1 << CONFIG_INDEX_GAME)
#define CONFIG_ALL     0xFF

#define CONFIG_SOURCE_DEFAULT 0
#define CONFIG_SOURCE_USER    1
#define CONFIG_SOURCE_DLOAD   2 // Downloaded from the network

// Items for per-game config files.
#define CONFIG_ITEM_NAME         "#Name"
#define CONFIG_ITEM_LONGNAME     "#LongName"
#define CONFIG_ITEM_SIZE         "#Size"
#define CONFIG_ITEM_FORMAT       "#Format"
#define CONFIG_ITEM_MEDIA        "#Media"
#define CONFIG_ITEM_STARTUP      "#Startup"
#define CONFIG_ITEM_ALTSTARTUP   "$AltStartup"
#define CONFIG_ITEM_VMC          "$VMC"
#define CONFIG_ITEM_COMPAT       "$Compatibility"
#define CONFIG_ITEM_DMA          "$DMA"
#define CONFIG_ITEM_DNAS         "$DNAS"
#define CONFIG_ITEM_CONFIGSOURCE "$ConfigSource"

// Per-game parental lock. When set, the parental lock password must be entered to start the game.
#define CONFIG_ITEM_PARENTAL_LOCK "$ParentalLock"

#define CONFIG_ITEM_OSD_SETTINGS_LANGID "$CustomLanguageValue"
#define CONFIG_ITEM_OSD_SETTINGS_SOURCE "$CustomLanguageSource"
#define CONFIG_ITEM_OSD_SETTINGS_ENABLE "$OSDSettingsEnable"
#define CONFIG_ITEM_OSD_SETTINGS_TV_ASP "$OSDAspectRatio"
#define CONFIG_ITEM_OSD_SETTINGS_VMODE  "$OSDVideoMode"
// Per-Game GSM keys. -Bat-
#define CONFIG_ITEM_GSMSOURCE           "$GSMSource"
#define CONFIG_ITEM_ENABLEGSM           "$EnableGSM"
#define CONFIG_ITEM_GSMVMODE            "$GSMVMode"
#define CONFIG_ITEM_GSMXOFFSET          "$GSMXOffset"
#define CONFIG_ITEM_GSMYOFFSET          "$GSMYOffset"
#define CONFIG_ITEM_GSMFIELDFIX         "$GSMFIELDFix"

// Per-Game CHEAT keys. -Bat-
#define CONFIG_ITEM_CHEATSSOURCE           "$CheatsSource"
#define CONFIG_ITEM_ENABLECHEAT            "$EnableCheat"
#define CONFIG_ITEM_CHEATMODE              "$CheatMode"
#define CONFIG_ITEM_CHEAT_SELECTION_PREFIX "$CheatSel"

#define CONFIG_ITEM_PADEMUSOURCE     "$PADEMUSource"
#define CONFIG_ITEM_ENABLEPADEMU     "$EnablePadEmu"
#define CONFIG_ITEM_PADEMUSETTINGS   "$PadEmuSettings"
#define CONFIG_ITEM_PADMACROSETTINGS "$PadMacroSettings"
#define CONFIG_ITEM_PADMACROSOURCE   "$PadMacroSource"

// OPL config keys
#define CONFIG_OPL_THEME                "theme"
#define CONFIG_OPL_LANGUAGE             "language_text"
#define CONFIG_OPL_SCROLLING            "scrolling"
#define CONFIG_OPL_BGCOLOR              "bg_color"
#define CONFIG_OPL_TEXTCOLOR            "text_color"
#define CONFIG_OPL_UI_TEXTCOLOR         "ui_text_color"
#define CONFIG_OPL_SEL_TEXTCOLOR        "sel_text_color"
#define CONFIG_OPL_ENABLE_NOTIFICATIONS "enable_notifications"
#define CONFIG_OPL_ENABLE_COVERART      "enable_coverart"
#define CONFIG_OPL_WIDESCREEN           "wide_screen"
#define CONFIG_OPL_VMODE                "vmode"
#define CONFIG_OPL_XOFF                 "xoff"
#define CONFIG_OPL_YOFF                 "yoff"
#define CONFIG_OPL_OVERSCAN             "overscan"
#define CONFIG_OPL_DISABLE_DEBUG        "disable_debug"
#define CONFIG_OPL_PS2LOGO              "ps2logo"
#define CONFIG_OPL_HDD_GAME_LIST_CACHE  "hdd_game_list_cache"
#define CONFIG_OPL_EXIT_PATH            "exit_path"
#define CONFIG_OPL_AUTO_SORT            "autosort"
#define CONFIG_OPL_AUTO_REFRESH         "autorefresh"
#define CONFIG_OPL_DEFAULT_DEVICE       "default_device"
#define CONFIG_OPL_ENABLE_WRITE         "enable_delete_rename"
#define CONFIG_OPL_HDD_SPINDOWN         "hdd_spindown"
#define CONFIG_OPL_BDM_PREFIX           "usb_prefix" // Leave this "usb" for compatibility
#define CONFIG_OPL_ETH_PREFIX           "eth_prefix"
#define CONFIG_OPL_REMEMBER_LAST        "remember_last"
#define CONFIG_OPL_AUTOSTART_LAST       "autostart_last"
#define CONFIG_OPL_BDM_MODE             "usb_mode" // Leave this "usb" for compatibility
#define CONFIG_OPL_HDD_MODE             "hdd_mode"
#define CONFIG_OPL_ETH_MODE             "eth_mode"
#define CONFIG_OPL_APP_MODE             "app_mode"
#define CONFIG_OPL_BDM_CACHE            "bdm_cache"
#define CONFIG_OPL_HDD_CACHE            "hdd_cache"
#define CONFIG_OPL_SMB_CACHE            "smb_cache"
#define CONFIG_OPL_ENABLE_ILINK         "enable_ilink"
#define CONFIG_OPL_ENABLE_MX4SIO        "enable_mx4sio"
#define CONFIG_OPL_ENABLE_BDMHDD        "enable_bdm_hdd"
#define CONFIG_OPL_SWAP_SEL_BUTTON      "swap_select_btn"
#define CONFIG_OPL_PARENTAL_LOCK_PWD    "parental_lock_password"
#define CONFIG_OPL_SFX                  "enable_sfx"
#define CONFIG_OPL_BOOT_SND             "enable_boot_snd"
#define CONFIG_OPL_BGM                  "enable_bgm"
#define CONFIG_OPL_SFX_VOLUME           "sfx_volume"
#define CONFIG_OPL_BOOT_SND_VOLUME      "boot_snd_volume"
#define CONFIG_OPL_BGM_VOLUME           "bgm_volume"
#define CONFIG_OPL_DEFAULT_BGM_PATH     "default_bgm_path"
#define CONFIG_OPL_XSENSITIVITY         "x_sensitivity"
#define CONFIG_OPL_YSENSITIVITY         "y_sensitivity"

// USB Controller config keys
#define CONFIG_OPL_USB_CONTROLLER_ENABLE        "usb_controller_enable"
#define CONFIG_OPL_USB_CONTROLLER_TYPE          "usb_controller_type"
#define CONFIG_OPL_USB_CONTROLLER_AUTO_DETECT   "usb_controller_auto_detect"
#define CONFIG_OPL_USB_CONTROLLER_PORT          "usb_controller_port"
#define CONFIG_OPL_USB_CONTROLLER_VENDOR_ID     "usb_controller_vendor_id"
#define CONFIG_OPL_USB_CONTROLLER_PRODUCT_ID    "usb_controller_product_id"
#define CONFIG_OPL_USB_CONTROLLER_DEADZONE      "usb_controller_deadzone"
#define CONFIG_OPL_USB_CONTROLLER_RUMBLE        "usb_controller_rumble"

// USB Controller Button Remap
#define CONFIG_OPL_USB_REMAP_UP                 "usb_remap_up"
#define CONFIG_OPL_USB_REMAP_DOWN               "usb_remap_down"
#define CONFIG_OPL_USB_REMAP_LEFT               "usb_remap_left"
#define CONFIG_OPL_USB_REMAP_RIGHT              "usb_remap_right"
#define CONFIG_OPL_USB_REMAP_START              "usb_remap_start"
#define CONFIG_OPL_USB_REMAP_SELECT             "usb_remap_select"
#define CONFIG_OPL_USB_REMAP_L3                 "usb_remap_l3"
#define CONFIG_OPL_USB_REMAP_R3                 "usb_remap_r3"
#define CONFIG_OPL_USB_REMAP_SQUARE             "usb_remap_square"
#define CONFIG_OPL_USB_REMAP_CROSS              "usb_remap_cross"
#define CONFIG_OPL_USB_REMAP_CIRCLE             "usb_remap_circle"
#define CONFIG_OPL_USB_REMAP_TRIANGLE           "usb_remap_triangle"
#define CONFIG_OPL_USB_REMAP_L1                 "usb_remap_l1"
#define CONFIG_OPL_USB_REMAP_R1                 "usb_remap_r1"
#define CONFIG_OPL_USB_REMAP_L2                 "usb_remap_l2"
#define CONFIG_OPL_USB_REMAP_R2                 "usb_remap_r2"
#define CONFIG_OPL_USB_REMAP_L_ANALOG_UP        "usb_remap_l_analog_up"
#define CONFIG_OPL_USB_REMAP_L_ANALOG_DOWN      "usb_remap_l_analog_down"
#define CONFIG_OPL_USB_REMAP_L_ANALOG_LEFT      "usb_remap_l_analog_left"
#define CONFIG_OPL_USB_REMAP_L_ANALOG_RIGHT     "usb_remap_l_analog_right"
#define CONFIG_OPL_USB_REMAP_R_ANALOG_UP        "usb_remap_r_analog_up"
#define CONFIG_OPL_USB_REMAP_R_ANALOG_DOWN      "usb_remap_r_analog_down"
#define CONFIG_OPL_USB_REMAP_R_ANALOG_LEFT      "usb_remap_r_analog_left"
#define CONFIG_OPL_USB_REMAP_R_ANALOG_RIGHT     "usb_remap_r_analog_right"

// Network config keys
#define CONFIG_NET_ETH_LINKM          "eth_linkmode"
#define CONFIG_NET_PS2_DHCP           "ps2_ip_use_dhcp"
#define CONFIG_NET_PS2_IP             "ps2_ip_addr"
#define CONFIG_NET_PS2_NETM           "ps2_netmask"
#define CONFIG_NET_PS2_GATEW          "ps2_gateway"
#define CONFIG_NET_PS2_DNS            "ps2_dns"
#define CONFIG_NET_SMB_NB_ADDR        "smb_share_nb_addr"
#define CONFIG_NET_SMB_IP_ADDR        "smb_ip"
#define CONFIG_NET_SMB_NBNS           "smb_share_use_nbns"
#define CONFIG_NET_SMB_SHARE          "smb_share"
#define CONFIG_NET_SMB_USER           "smb_user"
#define CONFIG_NET_SMB_PASSW          "smb_pass"
#define CONFIG_NET_SMB_PORT           "smb_port"
#define CONFIG_NET_NBD_DEFAULT_EXPORT "nbd_default_export"

#define CONFIG_KEY_NAME_LEN  32
#define CONFIG_KEY_VALUE_LEN 256

struct config_value_t
{
    // Including the NULL terminator
    char key[CONFIG_KEY_NAME_LEN];
    char val[CONFIG_KEY_VALUE_LEN];

    struct config_value_t *next;
};

typedef struct
{
    int type;
    struct config_value_t *head;
    struct config_value_t *tail;
    char *filename;
    int modified;
    u32 uid;
} config_set_t;

void configInit(char *prefix);
void configSetMove(char *prefix);
void configMove(config_set_t *configSet, const char *fileName);
void configEnd();
config_set_t *configAlloc(int type, config_set_t *configSet, char *fileName);
void configFree(config_set_t *configSet);
config_set_t *configGetByType(int type);
int configSetStr(config_set_t *configSet, const char *key, const char *value);
int configGetStr(config_set_t *configSet, const char *key, const char **value);
int configGetStrCopy(config_set_t *configSet, const char *key, char *value, int length);
int configSetInt(config_set_t *configSet, const char *key, const int value);
int configGetInt(config_set_t *configSet, const char *key, int *value);
int configSetColor(config_set_t *configSet, const char *key, unsigned char *color);
int configGetColor(config_set_t *configSet, const char *key, unsigned char *color);
int configRemoveKey(config_set_t *configSet, const char *key);
void configMerge(config_set_t *dest, const config_set_t *source);

void configGetDiscIDBinary(config_set_t *configSet, void *dst);

int configRead(config_set_t *configSet);
int configReadBuffer(config_set_t *configSet, const void *buffer, int size);
int configReadMulti(int types);
int configWrite(config_set_t *configSet);
int configWriteMulti(int types);
void configClear(config_set_t *configSet);

void configGetVMC(config_set_t *configSet, char *vmc, int length, int slot);
void configSetVMC(config_set_t *configSet, const char *vmc, int slot);
void configRemoveVMC(config_set_t *configSet, int slot);

char *configGetDir(void);
void configPrepareNotifications(char *prefix);

#endif
