package com.ibb.tvmulti

import android.Manifest
import android.annotation.SuppressLint
import android.app.Application
import android.content.pm.PackageManager
import android.os.Build
import androidx.core.content.ContextCompat
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothSocket
import android.content.Context
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import java.io.BufferedReader
import java.io.IOException
import java.io.InputStreamReader
import java.io.OutputStream
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

private val SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")
private const val LOG_MAX = 200

data class UiState(
    val connected: Boolean = false,
    val device: DeviceState? = null,
    val selectedModel: Int = -1,
    val lastStatus: String = "",     // OK / FAIL / UNVERIFIED
    val lastText: String = "",
    val pendingIds: Int = 0,
    val log: List<String> = emptyList(),
    /** модель -> підтверджені readback рівні потужності (raw) */
    val confirmedPower: Map<Int, Set<Int>> = emptyMap(),
    /** дозволити частоти поза паспортним діапазоном (спроба) */
    val extendedRange: Boolean = false,
)

private data class Pending(val op: String, val arg: Int, val model: Int)

/**
 * Зв'язок Bluetooth Classic SPP з ESP32 і розбір протоколу.
 * Жодна команда не вважається виконаною, доки не прийде RES з readback.
 */
class VtxLinkModel(app: Application) : AndroidViewModel(app) {

    private val prefs = app.getSharedPreferences("vtx_confirmed", Context.MODE_PRIVATE)
    private val _ui = MutableStateFlow(UiState(confirmedPower = loadConfirmed()))
    val ui: StateFlow<UiState> = _ui.asStateFlow()

    private var socket: BluetoothSocket? = null
    private var out: OutputStream? = null
    private var readJob: Job? = null
    private var nextId = 1
    private val pending = ConcurrentHashMap<Int, Pending>()

    // ---------- Підключення ----------
    @SuppressLint("MissingPermission")
    fun connect() {
        if (_ui.value.connected || readJob?.isActive == true) return
        readJob = viewModelScope.launch(Dispatchers.IO) {
            try {
                connectInternal()
            } catch (e: SecurityException) {
                // Немає дозволу BLUETOOTH_CONNECT: раніше це вбивало застосунок
                log("Немає дозволу Bluetooth (BLUETOOTH_CONNECT). Дозвольте його в налаштуваннях застосунку.")
            } catch (e: Exception) {
                log("Помилка підключення: ${e.javaClass.simpleName}: ${e.message}")
            } finally {
                closeSocket()
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun connectInternal() {
        val ctx = getApplication<Application>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S &&
            ContextCompat.checkSelfPermission(ctx, Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED
        ) {
            log("Немає дозволу BLUETOOTH_CONNECT. Натисніть «Підключити» ще раз і дозвольте.")
            return
        }
        val adapter = BluetoothAdapter.getDefaultAdapter()
        if (adapter == null) { log("Bluetooth недоступний на цьому телефоні"); return }
        if (!adapter.isEnabled) { log("Увімкніть Bluetooth"); return }
        val dev = adapter.bondedDevices?.firstOrNull { it.name?.startsWith("IBB-TV-MULTI") == true }
        if (dev == null) {
            log("Пристрій IBB-TV-MULTI не спарений. Спаруйте його в налаштуваннях Bluetooth.")
            return
        }
        adapter.cancelDiscovery()
        val s = dev.createRfcommSocketToServiceRecord(SPP_UUID)
        s.connect()
        socket = s
        out = s.outputStream
        _ui.update { it.copy(connected = true) }
        log("Підключено: ${dev.name}")
        send("STATE")
        val reader = BufferedReader(InputStreamReader(s.inputStream))
        while (true) {
            val line = reader.readLine() ?: break
            onLine(line.trim())
        }
        log("Зв'язок розірвано")
    }

    fun disconnect() {
        closeSocket()
        readJob?.cancel()
    }

    private fun closeSocket() {
        try { socket?.close() } catch (_: IOException) {}
        socket = null
        out = null
        _ui.update { it.copy(connected = false, device = null, selectedModel = -1) }
    }

    // ---------- Відправка ----------
    private fun send(cmd: String, pend: Pending? = null): Int {
        val id = nextId++
        if (pend != null) {
            pending[id] = pend
            _ui.update { it.copy(pendingIds = pending.size) }
        }
        viewModelScope.launch(Dispatchers.IO) {
            try {
                val o = out ?: throw IOException("немає з'єднання")
                o.write("#$id $cmd\n".toByteArray())
                o.flush()
            } catch (e: IOException) {
                pending.remove(id)
                log("Не відправлено «$cmd»: ${e.message}")
            }
        }
        return id
    }

    fun selectVtx(model: Int) {
        if (!_ui.value.connected) { log("Немає з'єднання"); return }
        _ui.update { it.copy(selectedModel = model, lastStatus = "", lastText = "") }
        send(if (model < 0) "SELECT -1" else "SELECT $model", Pending("SELECT", model, model))
    }

    /** Частоту перевіряємо в застосунку до відправки, а остаточно — прошивка readback. */
    fun setExtended(on: Boolean) { _ui.update { it.copy(extendedRange = on) } }

    fun setFreq(mhz: Int) {
        val m = currentModel() ?: run { log("Спершу оберіть VTX"); return }
        val lo = if (_ui.value.extendedRange) m.hardMinMhz else m.freqMinMhz
        val hi = if (_ui.value.extendedRange) m.hardMaxMhz else m.freqMaxMhz
        if (mhz !in lo..hi) {
            log("Частота ${mhz} поза діапазоном ${lo}–${hi} MHz для ${m.name}")
            return
        }
        send("FREQ $mhz", Pending("FREQ", mhz, m.index))
    }

    fun setPower(raw: Int) {
        val m = currentModel() ?: run { log("Спершу оберіть VTX"); return }
        send("POWER $raw", Pending("POWER", raw, m.index))
    }

    fun pit(on: Boolean = true) {
        val m = currentModel() ?: run { log("Спершу оберіть VTX"); return }
        send(if (on) "PIT" else "UNPIT", Pending("PIT", if (on) 1 else 0, m.index))
    }

    fun refresh() {
        val m = currentModel() ?: run { log("Спершу оберіть VTX"); return }
        send("INFO", Pending("INFO", 0, m.index))
    }

    fun offAll() {
        send("OFF", Pending("OFF", 0, -1))
        _ui.update { it.copy(selectedModel = -1) }
    }

    fun currentModel(): VtxModel? = VTX_MODELS.getOrNull(_ui.value.selectedModel)

    // ---------- Прийом ----------
    private fun onLine(line: String) {
        log(line)
        when {
            line.startsWith("STATE ") -> parseState(line)
            line.startsWith("INFO ") -> parseInfo(line)
            line.startsWith("RES #") -> parseResult(line)
        }
    }

    private fun parseState(line: String) {
        val kv = line.removePrefix("STATE ").split(' ')
            .filter { it.contains('=') }
            .associate { it.substringBefore('=') to it.substringAfter('=') }
        val dev = DeviceState(
            sel = kv["sel"]?.toIntOrNull() ?: -1,
            powered = kv["pw"] == "1",
            state = kv["st"] ?: "",
            freq = kv["freq"]?.toIntOrNull() ?: 0,
            raw = kv["raw"]?.toIntOrNull() ?: 0,
            pit = kv["pit"] == "1",
            relays = kv["relays"] ?: "",
        )
        _ui.update { st -> st.copy(device = dev.copy(info = if (dev.sel == st.device?.sel) st.device?.info else null)) }
    }

    private fun parseInfo(line: String) {
        val kv = line.removePrefix("INFO ").split(' ')
            .filter { it.contains('=') }
            .associate { it.substringBefore('=') to it.substringAfter('=') }
        val lv = (kv["lv"] ?: "-").split('/').mapNotNull { it.toIntOrNull() }
        val info = VtxInfo(
            proto = kv["proto"] ?: "",
            saVer = kv["sa_ver"]?.toIntOrNull() ?: -1,
            rMin = kv["rmin"]?.toIntOrNull() ?: 0,
            rMax = kv["rmax"]?.toIntOrNull() ?: 0,
            rPow = kv["rpow"]?.toIntOrNull() ?: 0,
            levelsDbm = lv,
        )
        _ui.update { st -> st.copy(device = st.device?.copy(info = info)) }
    }

    private fun parseResult(line: String) {
        // RES #<id> <OK|FAIL|UNVERIFIED> ...
        val parts = line.split(' ')
        val id = parts.getOrNull(1)?.removePrefix("#")?.toIntOrNull() ?: return
        val status = parts.getOrNull(2) ?: ""
        val pend = pending.remove(id)
        val text = line.substringAfter("#$id ").substringAfter(' ')

        if (pend != null && status == "OK" && pend.op == "POWER") {
            val readback = Regex("readback=(\\d+)").find(line)?.groupValues?.get(1)?.toIntOrNull()
            if (readback != null && readback == pend.arg) {
                confirmPower(pend.model, readback)
            }
        }
        _ui.update { it.copy(
            lastStatus = status,
            lastText = text,
            pendingIds = pending.size,
        ) }
    }

    // ---------- Підтверджені рівні потужності ----------
    private fun loadConfirmed(): Map<Int, Set<Int>> {
        val res = mutableMapOf<Int, Set<Int>>()
        for (m in VTX_MODELS) {
            val s = prefs.getStringSet("power_${m.index}", emptySet()) ?: emptySet()
            res[m.index] = s.mapNotNull { it.toIntOrNull() }.toSet()
        }
        return res
    }

    private fun confirmPower(model: Int, raw: Int) {
        val cur = _ui.value.confirmedPower.toMutableMap()
        val set = (cur[model] ?: emptySet()) + raw
        cur[model] = set
        prefs.edit().putStringSet("power_$model", set.map { it.toString() }.toSet()).apply()
        _ui.update { it.copy(confirmedPower = cur) }
    }

    // ---------- Журнал ----------
    private fun log(line: String) {
        _ui.update { st ->
            val cur = st.log
            val next = if (cur.size >= LOG_MAX) cur.drop(cur.size - LOG_MAX + 1) + line else cur + line
            st.copy(log = next)
        }
    }

    override fun onCleared() {
        disconnect()
        super.onCleared()
    }
}
