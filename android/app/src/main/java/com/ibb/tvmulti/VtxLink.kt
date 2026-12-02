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
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull

private val SPP_UUID: UUID = UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")
private const val LOG_MAX = 900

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
    /** іде діагностика (PROBE) */
    val probing: Boolean = false,
    /** результати діагностики за номером VTX */
    val probeResults: Map<Int, ProbeResult> = emptyMap(),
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
    private var probeJob: Job? = null
    private var lastProbeVtx = -1
    private var selectRetried = false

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
        if (_ui.value.probing) { log("Іде діагностика — зачекайте"); return }
        selectRetried = false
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
        // Сітка: прошивка повідомляє її в INFO (gbase/gstep), інакше — відома для моделі.
        val g = _ui.value.device?.info?.takeIf { it.gridStep > 0 }
        val gb = g?.gridBase ?: m.gridBase
        val gs = g?.gridStep ?: m.gridStep
        if (!isOnGrid(gb, gs, mhz)) {
            val a = snapToGrid(gb, gs, mhz, lo, hi)
            log("${m.name} приймає лише ${gb}+${gs}·n MHz; ${mhz} він би мовчки проігнорував. Найближча: ${a}")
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

    /** Діагностика одного VTX (вибраного). Прошивка вмикає живлення цього VTX і ~12 с слухає/питає лінію. */
    fun probeSelected() {
        val m = currentModel() ?: run { log("Спершу оберіть VTX"); return }
        if (_ui.value.probing) return
        probeJob = viewModelScope.launch {
            _ui.update { it.copy(probing = true) }
            probeOne(m.index)
            _ui.update { it.copy(probing = false) }
        }
    }

    /** Діагностика всіх 5 VTX по черзі; наприкінці живлення вимикається. ≈1 хв. */
    fun probeAll() {
        if (!_ui.value.connected) { log("Немає з'єднання"); return }
        if (_ui.value.probing) return
        probeJob = viewModelScope.launch {
            _ui.update { it.copy(probing = true, probeResults = emptyMap(), lastStatus = "", lastText = "Діагностика всіх VTX…") }
            for (m in VTX_MODELS) {
                if (!_ui.value.connected) break
                _ui.update { it.copy(selectedModel = m.index, lastText = "Діагностика ${m.shortName}… (≈12 с)") }
                probeOne(m.index)
            }
            if (_ui.value.connected) {
                send("SELECT -1", Pending("SELECT", -1, -1))
                _ui.update { it.copy(selectedModel = -1) }
            }
            _ui.update { it.copy(probing = false, lastStatus = "OK", lastText = "Діагностику завершено. Результати — у розділі «ДІАГНОСТИКА». Надішліть журнал.") }
        }
    }

    private suspend fun probeOne(n: Int) {
        val id = send("PROBE $n", Pending("PROBE", n, n))
        val done = withTimeoutOrNull(60_000) {
            while (pending.containsKey(id)) delay(200)
            true
        }
        if (done == null) { pending.remove(id); log("Діагностика VTX $n: немає відповіді за 60 с") }
    }

    /** Весь журнал одним текстом — для копіювання або надсилання. */
    fun logText(): String = _ui.value.log.joinToString("\n")

    fun currentModel(): VtxModel? = VTX_MODELS.getOrNull(_ui.value.selectedModel)

    // ---------- Прийом ----------
    private fun onLine(line: String) {
        log(line)
        when {
            line.startsWith("STATE ") -> parseState(line)
            line.startsWith("INFO ") -> parseInfo(line)
            line.startsWith("RES #") -> parseResult(line)
            line.startsWith("PRB ") -> parseProbe(line)
        }
    }

    private fun kvOf(line: String): Map<String, String> =
        line.split(' ').filter { it.contains('=') }.associate { it.substringBefore('=') to it.substringAfter('=') }

    private fun parseProbe(line: String) {
        when {
            line.startsWith("PRB start ") -> lastProbeVtx = kvOf(line)["vtx"]?.toIntOrNull() ?: -1
            line.startsWith("PRB result ") -> {
                val kv = kvOf(line)
                val v = kv["vtx"]?.toIntOrNull() ?: return
                val r = ProbeResult(v, kv["tramp"] ?: "none", kv["sa"] ?: "none", kv["proto"] ?: "", kv["line"] ?: "")
                _ui.update { st -> st.copy(probeResults = st.probeResults + (v to r)) }
            }
            line.startsWith("PRB hint:") -> {
                val h = line.removePrefix("PRB hint:").trim()
                val v = lastProbeVtx
                _ui.update { st ->
                    val cur = st.probeResults[v] ?: return@update st
                    st.copy(probeResults = st.probeResults + (v to cur.copy(hint = h)))
                }
            }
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
            link = kv["link"] ?: "",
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
            rpt = kv["rpt"]?.toIntOrNull() ?: 0,
            link = kv["link"] ?: "",
            blind = kv["blind"] == "1",
            gridBase = kv["gbase"]?.toIntOrNull() ?: 0,
            gridStep = kv["gstep"]?.toIntOrNull() ?: 0,
        )
        _ui.update { st -> st.copy(device = st.device?.copy(info = info)) }
    }

    private fun parseResult(line: String) {
        // RES #<id> <OK|FAIL|UNVERIFIED> ...
        val parts = line.split(' ')
        val id = parts.getOrNull(1)?.removePrefix("#")?.toIntOrNull() ?: return
        val status = parts.getOrNull(2) ?: ""
        val pend = pending.remove(id)

        if (pend != null && status == "OK" && pend.op == "POWER") {
            val readback = Regex("readback=(\\d+)").find(line)?.groupValues?.get(1)?.toIntOrNull()
            if (readback != null && readback == pend.arg) {
                confirmPower(pend.model, readback)
            }
        }
        _ui.update { it.copy(
            lastStatus = status,
            lastText = describe(status, line, pend),
            pendingIds = pending.size,
        ) }
        // VTX мовчав одразу після вмикання — він міг ще вантажитися: один автоматичний повтор запиту
        if (pend != null && pend.op == "SELECT" && pend.model >= 0 && status == "UNVERIFIED" && !selectRetried) {
            selectRetried = true
            viewModelScope.launch {
                delay(3000)
                if (_ui.value.selectedModel == pend.model && !_ui.value.probing) refresh()
            }
        }
    }

    /** Людське пояснення відповіді прошивки (сирий рядок лишається в журналі). */
    private fun describe(status: String, line: String, pend: Pending?): String {
        val kv = kvOf(line)
        val op = pend?.op ?: ""
        val ms = kv["ms"]?.let { " · ${it} мс" } ?: ""
        val reason = kv["reason"] ?: ""
        return when {
            op == "SELECT" && status == "OK" ->
                if (pend?.model == -1) "Живлення знято з усіх VTX"
                else "VTX відповів: ${kv["freq"] ?: "?"} MHz · лінк ${kv["link"] ?: "?"}$ms"
            op == "SELECT" && status == "UNVERIFIED" ->
                "VTX увімкнено, але на запит даних мовчить. Керування може працювати «наосліп» — перевіряйте приймачем. Натисніть ДІАГНОСТИКА$ms"
            op == "FREQ" && status == "OK" -> {
                val note = if (kv["note"] != null) " (канал підтверджено; частота в таблиці інша)" else ""
                "Частоту підтвердив VTX: ${kv["readback"] ?: kv["freq"]} MHz$note · лінк ${kv["link"] ?: "?"}$ms"
            }
            op == "FREQ" && status == "FAIL" && reason == "readback_mismatch" ->
                "VTX відповів іншою частотою: ${kv["readback"]} MHz (просили ${kv["freq"]})"
            op == "FREQ" && status == "FAIL" && reason == "freq_not_on_vtx_grid" ->
                "Цей VTX приймає лише ${kv["grid_base"]}+${kv["grid_step"]}·n MHz. Найближчі: ${kv["near_lo"]} або ${kv["near_hi"]}"
            op == "FREQ" && status == "FAIL" && reason == "out_of_vtx_range" ->
                "VTX підтримує лише ${kv["vtx_min"]}–${kv["vtx_max"]} MHz (просили ${kv["freq"]})"
            op == "FREQ" && status == "FAIL" -> "Частота відхилена: ${reason.replace('_', ' ')}"
            op == "POWER" && status == "OK" -> {
                val rpt = kv["rpt"]?.toIntOrNull() ?: 0
                "Потужність підтвердив VTX: код ${kv["readback"]}" + (if (rpt > 0) " · звітує фактичну ${rpt}" else "") + ms
            }
            op == "POWER" && status == "FAIL" && reason == "readback_mismatch" ->
                "VTX відповів іншим кодом: ${kv["readback"]} (просили ${kv["power_raw"]})"
            op == "PIT" && status == "OK" -> "Режим PIT підтвердив VTX$ms"
            (op == "FREQ" || op == "POWER" || op == "PIT") && status == "UNVERIFIED" ->
                if (kv["state"] == "CMD_SENT_UNVERIFIED") "Команду ${kv["cmd"]} ${kv["val"]} надіслано, але VTX не відповів на запит стану. Це не помилка: звірте результат на приймачі (VTX може не мати зворотного каналу)$ms"
                else "VTX не підтвердив: ${kv["pit_readback"]?.let { "PIT readback=$it" } ?: reason}$ms"
            op == "PROBE" && status == "OK" -> "Діагностика VTX ${kv["vtx"]}: ${kv["proto"]}, лінк ${kv["link"]}, лінія ${kv["line"]}$ms"
            op == "PROBE" -> "Діагностика VTX ${kv["vtx"]}: жоден протокол не відповів, лінія ${kv["line"]}$ms"
            op == "INFO" && status == "OK" -> "VTX відповів: ${kv["freq"]} MHz · лінк ${kv["link"] ?: "?"}$ms"
            op == "INFO" -> "VTX не відповідає на запити$ms"
            else -> line
        }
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
