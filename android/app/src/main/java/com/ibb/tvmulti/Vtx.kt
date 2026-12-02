package com.ibb.tvmulti

import kotlin.math.pow
import kotlin.math.roundToInt

/**
 * Модель VTX. Паспортний діапазон (freqMin/Max) показується за замовчуванням;
 * розширений (hardMin/Max) — для спроб: результат підтверджує тільки readback з VTX.
 * Рівні потужності з'являються як «підтверджені» лише після RES OK з readback
 * (або якщо їх повідомив сам VTX: SmartAudio 2.1 / Tramp 'r').
 */
enum class Proto { TRAMP, SMARTAUDIO }

data class PowerCandidate(val raw: Int, val label: String)

data class VtxModel(
    val index: Int,
    val name: String,
    val shortName: String,
    val proto: Proto,
    val band: String,
    val freqMinMhz: Int,
    val freqMaxMhz: Int,
    val hardMinMhz: Int,
    val hardMaxMhz: Int,
    val presets: List<Int>,
    val powerCandidates: List<PowerCandidate>,
    val powerNote: String,
    /** Сітка частот самого VTX (перевірено на залізі): допустимі gridBase + n*gridStep. 0 = сітки немає. */
    val gridBase: Int = 0,
    val gridStep: Int = 0,
) {
    val hasGrid: Boolean get() = gridStep > 0
}

/** Чи частота потрапляє на сітку VTX (для VTX без сітки — завжди так). */
fun isOnGrid(base: Int, step: Int, mhz: Int): Boolean = step <= 0 || (mhz >= base && (mhz - base) % step == 0)

/** Найближча частота сітки (для VTX без сітки повертає mhz без змін), обмежена діапазоном lo..hi. */
fun snapToGrid(base: Int, step: Int, mhz: Int, lo: Int, hi: Int): Int {
    if (step <= 0) return mhz.coerceIn(lo, hi)
    val firstN = maxOf(0, Math.floorDiv(lo - base + step - 1, step))   // перша точка сітки >= lo (сітка починається з base)
    val lastN = Math.floorDiv(hi - base, step)               // остання точка сітки <= hi
    if (firstN > lastN) return mhz.coerceIn(lo, hi)
    val n = ((mhz - base).toDouble() / step).roundToInt().coerceIn(firstN, lastN)
    return base + n * step
}

val VTX_MODELS: List<VtxModel> = listOf(
    VtxModel(
        index = 0, name = "SPOT DK1/DEC1", shortName = "SPOT", proto = Proto.TRAMP, band = "4.5",
        freqMinMhz = 4200, freqMaxMhz = 4996, hardMinMhz = 4000, hardMaxMhz = 5100,
        presets = listOf(4200, 4400, 4500, 4650, 4800, 4996),
        powerCandidates = listOf(PowerCandidate(14, "25"), PowerCandidate(27, "500"), PowerCandidate(30, "1000"), PowerCandidate(34, "MAX")),
        powerNote = "Tramp SPOT: коди 14/27/30/34 (за старим стендом ≈25/500/1000/MAX мВт)",
    ),
    VtxModel(
        index = 1, name = "RUSH MAX SOLO", shortName = "MAX SOLO", proto = Proto.SMARTAUDIO, band = "5.8",
        freqMinMhz = 5362, freqMaxMhz = 5945, hardMinMhz = 5300, hardMaxMhz = 5999,
        presets = listOf(5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917),
        powerCandidates = listOf(PowerCandidate(0, "25"), PowerCandidate(1, "500"), PowerCandidate(2, "1000"), PowerCandidate(3, "2500")),
        powerNote = "SmartAudio: 25/500/1000/2500 мВт (індекс 0-3; v2.1 — рівні від VTX)",
    ),
    VtxModel(
        index = 2, name = "PEAK THOR T67", shortName = "THOR T67", proto = Proto.SMARTAUDIO, band = "6.1-7.2",
        freqMinMhz = 6110, freqMaxMhz = 7210, hardMinMhz = 6000, hardMaxMhz = 7500,
        presets = listOf(6110, 6270, 6430, 6590, 6750, 6910, 7070, 7210),
        powerCandidates = listOf(PowerCandidate(0, "25"), PowerCandidate(1, "200"), PowerCandidate(2, "500"), PowerCandidate(3, "1000"), PowerCandidate(4, "3000")),
        powerNote = "SmartAudio: 25/200/500/1000/3000 мВт (індекс 0-4); частота — каналом A-U",
    ),
    VtxModel(
        index = 3, name = "iFlight BLITZ 1.2G", shortName = "BLITZ", proto = Proto.TRAMP, band = "1.2",
        freqMinMhz = 1080, freqMaxMhz = 1360, hardMinMhz = 1000, hardMaxMhz = 1400,
        presets = listOf(1080, 1120, 1160, 1200, 1240, 1280, 1320, 1360),
        powerCandidates = listOf(PowerCandidate(25, "25"), PowerCandidate(400, "400"), PowerCandidate(800, "800"), PowerCandidate(1600, "1600")),
        powerNote = "Tramp: значення таблиці iFlight",
        gridBase = 1080, gridStep = 40,
    ),
    VtxModel(
        index = 4, name = "RUSHFPV 3.3G", shortName = "RUSH 3.3", proto = Proto.TRAMP, band = "3.3",
        freqMinMhz = 3330, freqMaxMhz = 3470, hardMinMhz = 3330, hardMaxMhz = 3470,
        presets = listOf(3330, 3350, 3370, 3390, 3410, 3430, 3450, 3470),
        powerCandidates = listOf(PowerCandidate(25, "25"), PowerCandidate(200, "200"), PowerCandidate(500, "500"), PowerCandidate(1000, "1000"), PowerCandidate(2000, "2000")),
        powerNote = "Tramp 3.3G 2W: рівні 25/200/1000/2000 мВт (200 перевірено на залізі); 8 каналів 3330–3470 крок 20",
        gridBase = 3330, gridStep = 20,
    ),
)

/** Дані з рядка INFO: те, що про себе повідомив VTX. */
data class VtxInfo(
    val proto: String,
    val saVer: Int,          // -1 невідомо, 0=v1, 1=v2, 2=v2.1
    val rMin: Int,
    val rMax: Int,
    val rPow: Int,
    val levelsDbm: List<Int>,
    val rpt: Int = 0,        // Tramp: фактична потужність, яку звітує VTX (байти 8-9 відповіді 'v')
    val link: String = "",   // який спосіб лінії запрацював: tramp-od / tramp-pp / sa-n-pp / sa-n-od / sa-i-pp / unknown
    val blind: Boolean = false,   // VTX не відповідає на запити (readback недоступний)
    val gridBase: Int = 0,        // сітка частот, яку повідомила прошивка (0 = немає)
    val gridStep: Int = 0,
)

/** Результат діагностики одного VTX (рядок «PRB result» від прошивки). */
data class ProbeResult(
    val vtx: Int,
    val tramp: String,
    val sa: String,
    val proto: String,
    val line: String,        // FLOATING / HELD_HIGH / HELD_LOW / OTHER
    val hint: String = "",
)

/** Стан пристрою, який прислала прошивка рядком STATE. */
data class DeviceState(
    val sel: Int,
    val powered: Boolean,
    val state: String,
    val freq: Int,
    val raw: Int,
    val pit: Boolean,
    val relays: String,
    val link: String = "",
    val info: VtxInfo? = null,
)

fun dbmToMw(dbm: Int): Int = 10.0.pow(dbm / 10.0).roundToInt()
