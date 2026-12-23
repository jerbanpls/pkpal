// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
package org.recompia.pkp

import org.recompia.pkp.ui.Ini
import org.recompia.pkp.ui.SettingsModel

/**
 * Link Play in pkp.ini ([net]), written for the game and read as the game reads it: runtime/src/services/ldn_protocol.cpp has the same rules, the keys of older
 * versions included.
 */
object LinkPlay {
    enum class Choice { OFF, HOME, INTERNET }

    /** [server] counts for INTERNET only: "<IPv4>[:<port>]", or "auto" (this device hosts, visitors type its address). */
    data class Setting(val choice: Choice, val server: String = "")

    const val HOST_PORT = 39660            // a hosting game, and the port of an address that names none
    const val RELAY_PORT = 47610           // a relay program
    private const val OLD_HOST_PORT = 47600
    private const val RETIRED_RELAY = "204.216.111.91"   // the old project's public relay: written by its app, not typed by a player

    private fun retired(relay: String) = relay.trim().substringBefore(':') == RETIRED_RELAY

    /** Before the game reads pkp.ini: Internet through that relay goes back to the home network. */
    fun dropRetiredRelay() {
        runCatching {
            val f = Ini.load(Paths.pkpIni)
            if (!retired(f.get("net", "relay").orEmpty())) return
            f.set("net", "internet", "false"); f.set("net", "relay", "")
            f.save(Paths.pkpIni)
        }
    }

    /** The port in "<IPv4>[:<port>]" (0: none given), or null when it is not an address a device can have. Host names are not taken. */
    fun portOf(s: String): Int? {
        val m = Regex("""(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?::(\d{1,5}))?""").matchEntire(s.trim()) ?: return null
        val ip = (1..4).map { m.groupValues[it].toInt() }
        if (ip.any { it > 255 } || ip[0] == 0 || ip[0] >= 224) return null
        val port = m.groupValues[5]
        return if (port.isEmpty()) 0 else port.toInt().takeIf { it in 1..65535 }
    }

    fun read(ini: Ini): Setting {
        fun net(key: String) = ini.get("net", key)?.trim()
        val mode = net("mode")?.lowercase() ?: "auto"
        val protocol = net("protocol")?.lowercase().orEmpty()
        return when {
            mode.isEmpty() || mode == "off" || mode == "0" -> Setting(Choice.OFF)
            protocol == "linkplay" -> Setting(Choice.INTERNET, net("server") ?: "auto")
            protocol.isNotEmpty() && protocol != "native" -> Setting(Choice.HOME)
            SettingsModel.truthy(net("internet")) -> older(mode, net("relay").orEmpty())
            else -> Setting(Choice.HOME)
        }
    }

    /** Writes a choice in the form of this version, without the keys of older ones; false (nothing changed): INTERNET without a usable address. */
    fun write(ini: Ini, choice: Choice, address: String): Boolean {
        if (choice == Choice.OFF) {
            ini.set("net", "mode", "off")
            return true
        }
        if (choice == Choice.INTERNET) {
            val port = portOf(address) ?: return false
            ini.set("net", "server", at(address, if (port == 0) RELAY_PORT else port).server)
        }
        ini.set("net", "protocol", if (choice == Choice.INTERNET) "linkplay" else "lan")
        ini.set("net", "mode", "auto")
        listOf("internet", "relay", "room_code").forEach { ini.remove("net", it) }
        return true
    }

    /** Internet play as an older version wrote it: a relay, a host's address (join:), or neither for a host. */
    private fun older(mode: String, relay: String): Setting {
        val home = Setting(Choice.HOME)
        if (relay.isNotEmpty()) {
            val port = portOf(relay) ?: return home
            return if (retired(relay)) home else at(relay, if (port == 0) RELAY_PORT else port)
        }
        if (mode.startsWith("join:")) {
            val address = mode.removePrefix("join:")
            val port = portOf(address) ?: return home
            return at(address, if (port == 0 || port == OLD_HOST_PORT) HOST_PORT else port)
        }
        return if (mode == "auto" || mode.startsWith("auto:")) Setting(Choice.INTERNET, "auto") else home
    }

    private fun at(address: String, port: Int) = Setting(Choice.INTERNET, address.trim().substringBefore(':') + ":" + port)
}
