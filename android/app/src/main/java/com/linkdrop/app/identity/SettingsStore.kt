package com.linkdrop.app.identity

import android.content.Context

class SettingsStore(context: Context) {
    private val prefs = context.getSharedPreferences("linkdrop_settings", Context.MODE_PRIVATE)

    var deviceName: String
        get() = prefs.getString("device_name", "") ?: ""
        set(value) = prefs.edit().putString("device_name", value).apply()

    var enableUdp: Boolean
        get() = prefs.getBoolean("enable_udp", true)
        set(value) = prefs.edit().putBoolean("enable_udp", value).apply()

    var enableMdns: Boolean
        get() = prefs.getBoolean("enable_mdns", true)
        set(value) = prefs.edit().putBoolean("enable_mdns", value).apply()

    var clipboardSync: Boolean
        get() = prefs.getBoolean("clipboard_sync", true)
        set(value) = prefs.edit().putBoolean("clipboard_sync", value).apply()

    var dontSyncPasswords: Boolean
        get() = prefs.getBoolean("dont_sync_passwords", true)
        set(value) = prefs.edit().putBoolean("dont_sync_passwords", value).apply()

    var startOnBoot: Boolean
        get() = prefs.getBoolean("start_on_boot", true)
        set(value) = prefs.edit().putBoolean("start_on_boot", value).apply()

    var autoConfirmPairing: Boolean
        get() = prefs.getBoolean("auto_confirm_pairing", false)
        set(value) = prefs.edit().putBoolean("auto_confirm_pairing", value).apply()

    var downloadsFolder: String
        get() = prefs.getString("downloads_folder", "Download/LinkDrop")
            ?: "Download/LinkDrop"
        set(value) = prefs.edit().putString("downloads_folder", value).apply()
}
