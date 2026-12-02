package com.ibb.tvmulti

import android.Manifest
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Bedtime
import androidx.compose.material.icons.filled.Bluetooth
import androidx.compose.material.icons.filled.BluetoothConnected
import androidx.compose.material.icons.filled.Bolt
import androidx.compose.material.icons.filled.BugReport
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.ContentCopy
import androidx.compose.material.icons.filled.Share
import androidx.compose.material.icons.filled.ExpandLess
import androidx.compose.material.icons.filled.ExpandMore
import androidx.compose.material.icons.filled.PowerSettingsNew
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.SettingsInputAntenna
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material.icons.filled.WbSunny
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel

private val Bg = Color(0xFF0C0F08)
private val Panel = Color(0xFF181D12)
private val PanelHi = Color(0xFF232B17)
private val Khaki = Color(0xFFC2AE6F)
private val Olive = Color(0xFF5B6B3A)
private val OliveDark = Color(0xFF3A4624)
private val TextMain = Color(0xFFEDE6CC)
private val Muted = Color(0xFF8F8A70)
private val Ok = Color(0xFF93BF6B)
private val Warn = Color(0xFFD9A441)
private val Err = Color(0xFFD0604E)
private val Line = Color(0xFF2E3720)

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            MaterialTheme(
                colorScheme = darkColorScheme(
                    primary = Khaki,
                    background = Bg,
                    surface = Panel,
                    onBackground = TextMain,
                    onSurface = TextMain,
                ),
            ) {
                AppScreen()
            }
        }
    }
}

@Composable
private fun AppScreen(vm: VtxLinkModel = viewModel()) {
    val ui by vm.ui.collectAsStateWithLifecycle()

    val permLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission(),
    ) { granted -> if (granted) vm.connect() }

    val scroll = rememberScrollState()
    Column(
        Modifier
            .fillMaxSize()
            .background(Bg)
            .statusBarsPadding()
            .verticalScroll(scroll)
            .padding(14.dp),
        verticalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        Header(
            connected = ui.connected,
            onToggle = {
                if (ui.connected) vm.disconnect()
                else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) permLauncher.launch(Manifest.permission.BLUETOOTH_CONNECT)
                else vm.connect()
            },
        )

        TileGrid(ui = ui, vm = vm)

        val model = vm.currentModel()
        if (model != null && ui.connected) {
            ControlPanel(vm = vm, ui = ui, model = model)
        } else if (!ui.connected) {
            Hint("Спаруйте телефон з IBB-TV-MULTI у налаштуваннях Bluetooth, потім натисніть «Підключити».")
        } else {
            Hint("Оберіть VTX — буде ввімкнено тільки його живлення.")
        }

        ResultBar(status = ui.lastStatus, text = ui.lastText)
        DiagPanel(ui = ui, vm = vm)
        LogPanel(ui.log, vm)
        Spacer(Modifier.height(24.dp))
    }
}

// ---------- Верх ----------
@Composable
private fun Header(connected: Boolean, onToggle: () -> Unit) {
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Column(Modifier.weight(1f)) {
            Text("IBB TV MULTI", color = TextMain, fontSize = 24.sp, fontWeight = FontWeight.Black, letterSpacing = 1.sp)
            Text("5 VTX · один активний", color = Muted, fontSize = 13.sp)
        }
        Row(
            Modifier
                .clip(RoundedCornerShape(50))
                .background(if (connected) OliveDark else Panel)
                .border(BorderStroke(1.dp, if (connected) Ok else Line), RoundedCornerShape(50))
                .clickable { onToggle() }
                .padding(horizontal = 14.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Icon(
                if (connected) Icons.Filled.BluetoothConnected else Icons.Filled.Bluetooth,
                contentDescription = null,
                tint = if (connected) Ok else Khaki,
                modifier = Modifier.size(20.dp),
            )
            Text(if (connected) "Підключено" else "Підключити", color = TextMain, fontSize = 14.sp, fontWeight = FontWeight.SemiBold)
        }
    }
}

// ---------- Плитки VTX ----------
@Composable
private fun TileGrid(ui: UiState, vm: VtxLinkModel) {
    val tiles = VTX_MODELS.size + 1
    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        var i = 0
        while (i < tiles) {
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                for (c in 0 until 2) {
                    val idx = i + c
                    Box(Modifier.weight(1f)) {
                        if (idx < VTX_MODELS.size) {
                            val m = VTX_MODELS[idx]
                            VtxTile(
                                model = m,
                                selected = ui.selectedModel == m.index,
                                device = if (ui.selectedModel == m.index) ui.device else null,
                                enabled = ui.connected && !ui.probing,
                                onClick = { vm.selectVtx(m.index) },
                            )
                        } else if (idx == VTX_MODELS.size) {
                            OffTile(enabled = ui.connected && !ui.probing, onClick = { vm.offAll() })
                        }
                    }
                }
            }
            i += 2
        }
    }
}

@Composable
private fun VtxTile(model: VtxModel, selected: Boolean, device: DeviceState?, enabled: Boolean, onClick: () -> Unit) {
    val shape = RoundedCornerShape(22.dp)
    val on = selected && device?.powered == true
    Column(
        Modifier
            .fillMaxWidth()
            .aspectRatio(1f)
            .clip(shape)
            .background(if (selected) PanelHi else Panel)
            .border(BorderStroke(if (selected) 2.dp else 1.dp, if (selected) Khaki else Line), shape)
            .clickable(enabled = enabled) { onClick() }
            .padding(14.dp),
        verticalArrangement = Arrangement.SpaceBetween,
    ) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Icon(Icons.Filled.SettingsInputAntenna, null, tint = if (selected) Khaki else Muted, modifier = Modifier.size(22.dp))
            Spacer(Modifier.weight(1f))
            Box(
                Modifier
                    .size(12.dp)
                    .clip(CircleShape)
                    .background(if (on) Ok else Line),
            )
        }
        Column {
            Row(verticalAlignment = Alignment.Bottom) {
                Text(model.band, color = if (enabled) TextMain else Muted, fontSize = 38.sp, fontWeight = FontWeight.Black)
                Text(" ГГц", color = Muted, fontSize = 14.sp, modifier = Modifier.padding(bottom = 7.dp))
            }
            Text(model.shortName, color = if (selected) Khaki else TextMain, fontSize = 15.sp, fontWeight = FontWeight.Bold)
            Text(
                when {
                    on && (device?.freq ?: 0) > 0 -> "${device?.freq} MHz"
                    selected -> "увімкнення…"
                    else -> if (model.proto == Proto.TRAMP) "Tramp" else "SmartAudio"
                },
                color = if (on) Ok else Muted, fontSize = 12.sp,
            )
        }
    }
}

@Composable
private fun OffTile(enabled: Boolean, onClick: () -> Unit) {
    val shape = RoundedCornerShape(22.dp)
    Column(
        Modifier
            .fillMaxWidth()
            .aspectRatio(1f)
            .clip(shape)
            .background(Color(0xFF2A1612))
            .border(BorderStroke(1.dp, Err), shape)
            .clickable(enabled = enabled) { onClick() }
            .padding(14.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Icon(Icons.Filled.PowerSettingsNew, null, tint = Err, modifier = Modifier.size(46.dp))
        Spacer(Modifier.height(8.dp))
        Text("ВИМКНУТИ ВСЕ", color = Err, fontSize = 14.sp, fontWeight = FontWeight.Black, textAlign = TextAlign.Center)
        Text("живлення всіх 5", color = Muted, fontSize = 12.sp)
    }
}

// ---------- Панель керування ----------
@Composable
private fun ControlPanel(vm: VtxLinkModel, ui: UiState, model: VtxModel) {
    val dev = ui.device
    val stateOk = dev?.state == "CONFIG_CONFIRMED"
    Column(
        Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(24.dp))
            .background(Panel)
            .border(BorderStroke(1.dp, Line), RoundedCornerShape(24.dp))
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text(model.name, color = TextMain, fontSize = 20.sp, fontWeight = FontWeight.Bold)
                Text("${model.band} ГГц · ${if (model.proto == Proto.TRAMP) "IRC Tramp" else "SmartAudio"}", color = Muted, fontSize = 13.sp)
                val lk = dev?.link ?: ""
                if (lk.isNotEmpty() && lk != "unknown" && lk != "none") Text("лінк: $lk", color = Ok, fontSize = 11.sp)
                else if (dev != null && dev.powered) Text("лінк не визначено — VTX не відповідав", color = Warn, fontSize = 11.sp)
            }
            Chip(
                text = when (dev?.state) {
                    "CONFIG_CONFIRMED" -> "ПІДТВЕРДЖЕНО"
                    "ERROR" -> "ПОМИЛКА"
                    "PIT_CONFIRMED_BY_DEVICE" -> "PIT"
                    "POWER_ON_DATA_UNVERIFIED" -> "VTX МОВЧИТЬ"
                    "CMD_SENT_UNVERIFIED" -> "НАДІСЛАНО · НЕ ПІДТВЕРДЖЕНО"
                    "PIT_REQUESTED_UNVERIFIED" -> "PIT?"
                    else -> "…"
                },
                color = when {
                    stateOk || dev?.state == "PIT_CONFIRMED_BY_DEVICE" -> Ok
                    dev?.state == "ERROR" -> Err
                    else -> Warn
                },
            )
        }

        // Поточне
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Stat("ЧАСТОТА", if ((dev?.freq ?: 0) > 0) "${dev?.freq}" else "—", "MHz", Modifier.weight(1.3f))
            Stat("ПОТУЖН.", if (dev != null && dev.raw > 0) "${dev.raw}" else "—", powerSub(model, dev), Modifier.weight(1f))
            Stat("PIT", if (dev?.pit == true) "ТАК" else "НІ", "", Modifier.weight(0.8f))
        }

        FreqBlock(vm, ui, model, dev)
        PowerBlock(vm, ui, model, dev)
        ModesBlock(vm)
    }
}

private fun powerSub(model: VtxModel, dev: DeviceState?): String {
    if (dev == null) return ""
    val info = dev.info
    if (info != null && info.saVer == 2 && dev.raw in 1..60) return "≈${dbmToMw(dev.raw)} mW"
    return if (model.proto == Proto.TRAMP) "код" else "рівень"
}

@Composable
private fun Chip(text: String, color: Color) {
    Text(
        text, color = color, fontSize = 11.sp, fontWeight = FontWeight.Black, letterSpacing = 0.5.sp,
        modifier = Modifier
            .clip(RoundedCornerShape(50))
            .border(BorderStroke(1.dp, color), RoundedCornerShape(50))
            .padding(horizontal = 10.dp, vertical = 5.dp),
    )
}

@Composable
private fun Stat(label: String, value: String, sub: String, modifier: Modifier) {
    Column(
        modifier
            .clip(RoundedCornerShape(16.dp))
            .background(Bg)
            .padding(12.dp),
    ) {
        Text(label, color = Muted, fontSize = 10.sp, fontWeight = FontWeight.Bold, letterSpacing = 1.sp)
        Text(value, color = TextMain, fontSize = 24.sp, fontWeight = FontWeight.Black, fontFamily = FontFamily.Monospace)
        Text(sub, color = Muted, fontSize = 11.sp)
    }
}

@Composable
private fun SectionTitle(icon: ImageVector, text: String) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Icon(icon, null, tint = Khaki, modifier = Modifier.size(18.dp))
        Text(text, color = Khaki, fontSize = 12.sp, fontWeight = FontWeight.Black, letterSpacing = 1.5.sp)
    }
}

// ---------- Частота ----------
@Composable
private fun FreqBlock(vm: VtxLinkModel, ui: UiState, model: VtxModel, dev: DeviceState?) {
    val info = dev?.info
    val baseLo = if (ui.extendedRange) model.hardMinMhz else model.freqMinMhz
    val baseHi = if (ui.extendedRange) model.hardMaxMhz else model.freqMaxMhz
    // VTX сам повідомив свій діапазон (Tramp 'r') — звужуємо до нього, якщо перетин непорожній
    val vtxRange = info?.takeIf { it.rMax > it.rMin && maxOf(baseLo, it.rMin) <= minOf(baseHi, it.rMax) }
    val lo = if (vtxRange != null) maxOf(baseLo, vtxRange.rMin) else baseLo
    val hi = if (vtxRange != null) minOf(baseHi, vtxRange.rMax) else baseHi
    // Сітка частот VTX: з прошивки (INFO gbase/gstep), інакше відома для моделі. Поза сіткою VTX мовчки ігнорує команду.
    val gridInfo = info?.takeIf { it.gridStep > 0 }
    val gb = gridInfo?.gridBase ?: model.gridBase
    val gs = gridInfo?.gridStep ?: model.gridStep
    var target by remember(model.index) { mutableStateOf("") }
    // Підставляємо підтверджену частоту, коли вона прийшла
    LaunchedEffect(model.index, dev?.freq) {
        if (target.isEmpty() && (dev?.freq ?: 0) > 0) target = dev?.freq.toString()
    }
    val value = target.toIntOrNull()
    val onGrid = value != null && isOnGrid(gb, gs, value)
    val canApply = value != null && onGrid

    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        SectionTitle(Icons.Filled.Tune, "ЧАСТОТА")

        // Крок: квадратні кнопки (для VTX із сіткою — по каналах, щоб не потрапити на «мертву» частоту)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            val steps = if (gs > 0) listOf(-3, -2, -1, 1, 2, 3) else listOf(-50, -10, -1, 1, 10, 50)
            for (d in steps) {
                Box(Modifier.weight(1f)) {
                    SquareBtn(label = if (d > 0) "+$d" else "$d", sub = if (gs > 0) "кан." else "", highlighted = false) {
                        val base = value ?: dev?.freq?.takeIf { it > 0 } ?: model.presets.first()
                        target = if (gs > 0) {
                            val cur = snapToGrid(gb, gs, base, lo, hi)
                            snapToGrid(gb, gs, cur + d * gs, lo, hi).toString()
                        } else {
                            (base + d).coerceIn(lo, hi).toString()
                        }
                    }
                }
            }
        }

        // Пресети
        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            for (f in model.presets) {
                val cur = dev?.freq == f
                Text(
                    "$f",
                    color = if (cur) Bg else TextMain,
                    fontFamily = FontFamily.Monospace, fontWeight = FontWeight.Bold, fontSize = 14.sp,
                    modifier = Modifier
                        .clip(RoundedCornerShape(12.dp))
                        .background(if (cur) Khaki else Bg)
                        .border(BorderStroke(1.dp, if (cur) Khaki else Line), RoundedCornerShape(12.dp))
                        .clickable { target = f.toString() }
                        .padding(horizontal = 14.dp, vertical = 10.dp),
                )
            }
        }

        Row(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                value = target,
                onValueChange = { t -> target = t.filter { it.isDigit() }.take(4) },
                label = { Text("MHz") },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                modifier = Modifier.weight(1f),
            )
            Box(
                Modifier
                    .clip(RoundedCornerShape(16.dp))
                    .background(if (canApply) Khaki else Line)
                    .clickable(enabled = canApply) { value?.let { vm.setFreq(it) } }
                    .padding(horizontal = 22.dp, vertical = 18.dp),
            ) {
                Text("ЗАСТОСУВАТИ", color = Bg, fontWeight = FontWeight.Black, fontSize = 13.sp)
            }
        }

        if (value != null && !onGrid) {
            val near = snapToGrid(gb, gs, value, lo, hi)
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Text("$value MHz не на сітці VTX — він би мовчки проігнорував.", color = Warn, fontSize = 12.sp, modifier = Modifier.weight(1f))
                Text(
                    "→ $near",
                    color = Bg, fontFamily = FontFamily.Monospace, fontWeight = FontWeight.Bold, fontSize = 14.sp,
                    modifier = Modifier
                        .clip(RoundedCornerShape(12.dp))
                        .background(Warn)
                        .clickable { target = near.toString() }
                        .padding(horizontal = 14.dp, vertical = 10.dp),
                )
            }
        }

        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(Modifier.weight(1f)) {
                Text("Діапазон: $lo–$hi MHz", color = Muted, fontSize = 12.sp)
                if (gs > 0) Text("Сітка VTX: $gb + $gs·n MHz (тільки ці частоти)", color = Muted, fontSize = 12.sp)
                Text("Розширений діапазон — спроба; результат підтверджує тільки VTX.", color = Muted, fontSize = 11.sp)
            }
            Switch(
                checked = ui.extendedRange,
                onCheckedChange = { vm.setExtended(it) },
                colors = SwitchDefaults.colors(checkedTrackColor = Olive, checkedThumbColor = Khaki),
            )
        }
        if (info != null && info.rMax > 0) {
            Text("VTX повідомляє діапазон: ${info.rMin}–${info.rMax} MHz", color = Ok, fontSize = 12.sp)
        }
    }
}

// ---------- Потужність ----------
private data class PowerTile(val raw: Int, val title: String, val sub: String, val confirmed: Boolean)

@Composable
private fun PowerBlock(vm: VtxLinkModel, ui: UiState, model: VtxModel, dev: DeviceState?) {
    val info = dev?.info
    val confirmed = ui.confirmedPower[model.index] ?: emptySet()
    val tiles = mutableListOf<PowerTile>()

    if (model.proto == Proto.SMARTAUDIO) {
        if (info != null && info.saVer == 2 && info.levelsDbm.isNotEmpty()) {
            // SmartAudio 2.1: рівні повідомив сам VTX
            for (dbm in info.levelsDbm) tiles += PowerTile(dbm, "≈${dbmToMw(dbm)}", "$dbm dBm · від VTX", true)
        } else {
            // v1/v2 (або VTX ще не відповів): індекси таблиці з паспорта моделі
            for (c in model.powerCandidates) tiles += PowerTile(c.raw, c.label, "індекс ${c.raw}", confirmed.contains(c.raw))
        }
    } else {
        // Tramp: кандидати, плюс максимум, який повідомив VTX ('r')
        val maxP = info?.rPow ?: 0
        for (c in model.powerCandidates) {
            if (maxP > 0 && c.raw > maxP) continue
            tiles += PowerTile(c.raw, c.label, if (confirmed.contains(c.raw)) "VTX підтвердив" else if (c.label == c.raw.toString()) "тест" else "код ${c.raw}", confirmed.contains(c.raw))
        }
        for (v in confirmed) if (tiles.none { it.raw == v }) tiles += PowerTile(v, "$v", "VTX підтвердив", true)
    }

    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        SectionTitle(Icons.Filled.Bolt, "ПОТУЖНІСТЬ")
        if (tiles.isEmpty()) {
            Text(
                if (model.proto == Proto.SMARTAUDIO) "Рівні з'являться, коли VTX відповість по SmartAudio. Натисніть «Оновити»."
                else "Немає кандидатів.",
                color = Muted, fontSize = 12.sp,
            )
        }
        tiles.chunked(4).forEach { row ->
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                for (t in row) Box(Modifier.weight(1f)) {
                    SquareBtn(label = t.title, sub = t.sub, highlighted = t.confirmed, checked = dev?.raw == t.raw && t.confirmed) { vm.setPower(t.raw) }
                }
                repeat(4 - row.size) { Spacer(Modifier.weight(1f)) }
            }
        }
        Text(model.powerNote + ". Реальна потужність не вимірюється — це код, який підтвердив VTX.", color = Muted, fontSize = 11.sp)
    }
}

// ---------- Режими ----------
@Composable
private fun ModesBlock(vm: VtxLinkModel) {
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        SectionTitle(Icons.Filled.WbSunny, "РЕЖИМИ")
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Box(Modifier.weight(1f)) { IconBtn(Icons.Filled.Bedtime, "PIT", "знизити") { vm.pit(true) } }
            Box(Modifier.weight(1f)) { IconBtn(Icons.Filled.Bolt, "ВИХІД", "з PIT") { vm.pit(false) } }
            Box(Modifier.weight(1f)) { IconBtn(Icons.Filled.Refresh, "ОНОВИТИ", "запит VTX") { vm.refresh() } }
            Box(Modifier.weight(1f)) { IconBtn(Icons.Filled.BugReport, "ДІАГН.", "цей VTX") { vm.probeSelected() } }
        }
    }
}

// ---------- Загальні кнопки ----------
@Composable
private fun SquareBtn(label: String, sub: String, highlighted: Boolean, checked: Boolean = false, onClick: () -> Unit) {
    val shape = RoundedCornerShape(16.dp)
    Column(
        Modifier
            .fillMaxWidth()
            .aspectRatio(1f)
            .clip(shape)
            .background(if (checked) Olive else if (highlighted) OliveDark else Bg)
            .border(BorderStroke(if (checked) 2.dp else 1.dp, if (checked) Khaki else if (highlighted) Olive else Line), shape)
            .clickable { onClick() }
            .padding(4.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        if (checked) Icon(Icons.Filled.Check, null, tint = Khaki, modifier = Modifier.size(14.dp))
        Text(label, color = TextMain, fontSize = if (label.length > 4) 15.sp else 18.sp, fontWeight = FontWeight.Black, fontFamily = FontFamily.Monospace, maxLines = 1)
        if (sub.isNotEmpty()) Text(sub, color = if (highlighted) Ok else Muted, fontSize = 9.sp, textAlign = TextAlign.Center, maxLines = 2)
    }
}

@Composable
private fun IconBtn(icon: ImageVector, title: String, sub: String, onClick: () -> Unit) {
    val shape = RoundedCornerShape(18.dp)
    Column(
        Modifier
            .fillMaxWidth()
            .aspectRatio(1.2f)
            .clip(shape)
            .background(Bg)
            .border(BorderStroke(1.dp, Line), shape)
            .clickable { onClick() }
            .padding(6.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Icon(icon, null, tint = Khaki, modifier = Modifier.size(28.dp))
        Text(title, color = TextMain, fontSize = 13.sp, fontWeight = FontWeight.Black)
        Text(sub, color = Muted, fontSize = 10.sp)
    }
}

@Composable
private fun Hint(text: String) {
    Text(
        text, color = Muted, fontSize = 14.sp,
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(16.dp))
            .background(Panel)
            .padding(16.dp),
    )
}

// ---------- Діагностика ----------
@Composable
private fun DiagPanel(ui: UiState, vm: VtxLinkModel) {
    if (!ui.connected) return
    Column(
        Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(24.dp))
            .background(Panel)
            .border(BorderStroke(1.dp, Line), RoundedCornerShape(24.dp))
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        SectionTitle(Icons.Filled.BugReport, "ДІАГНОСТИКА")
        Text(
            "Проганяє кожен VTX: вмикає живлення, слухає лінію, питає по Tramp і SmartAudio (усі полярності) і показує, " +
                "що відповідає. ≈12 с на VTX, наприкінці все вимикається. Після неї надішліть журнал.",
            color = Muted, fontSize = 12.sp,
        )
        Text(
            "УВАГА: перед діагностикою на кожному VTX має бути антена або навантаження 50 Ω — VTX на кілька секунд отримує живлення.",
            color = Warn, fontSize = 12.sp, fontWeight = FontWeight.Bold,
        )
        Box(
            Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(16.dp))
                .background(if (ui.probing) Line else Khaki)
                .clickable(enabled = !ui.probing) { vm.probeAll() }
                .padding(vertical = 16.dp),
            contentAlignment = Alignment.Center,
        ) {
            Text(if (ui.probing) "ТРИВАЄ ДІАГНОСТИКА…" else "ДІАГНОСТИКА ВСІХ VTX", color = Bg, fontWeight = FontWeight.Black, fontSize = 14.sp)
        }
        for (m in VTX_MODELS) {
            val r = ui.probeResults[m.index] ?: continue
            val answered = r.tramp != "none" || r.sa != "none"
            Column(
                Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(14.dp))
                    .background(Bg)
                    .border(BorderStroke(1.dp, if (answered) Ok else Warn), RoundedCornerShape(14.dp))
                    .padding(12.dp),
                verticalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                Text(m.name, color = TextMain, fontWeight = FontWeight.Bold, fontSize = 14.sp)
                Text(
                    if (answered) "Відповідає: ${r.proto} · ${if (r.tramp != "none") r.tramp else r.sa}"
                    else "Не відповідає ні по Tramp, ні по SmartAudio",
                    color = if (answered) Ok else Warn, fontSize = 12.sp,
                )
                Text(
                    "Лінія даних: " + when (r.line) {
                        "FLOATING" -> "ні до чого не підтягнута (висить)"
                        "HELD_HIGH" -> "тримається HIGH ззовні (є підтяжка/VTX)"
                        "HELD_LOW" -> "тримається LOW ззовні (підтяжка до землі на вході VTX)"
                        else -> r.line
                    },
                    color = Muted, fontSize = 11.sp,
                )
                if (r.hint.isNotEmpty()) Text(r.hint, color = Muted, fontSize = 11.sp)
            }
        }
    }
}

private fun copyToClipboard(ctx: Context, text: String) {
    val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
    cm.setPrimaryClip(ClipData.newPlainText("IBB TV Multi log", text))
}

private fun shareText(ctx: Context, text: String) {
    val i = Intent(Intent.ACTION_SEND).apply {
        type = "text/plain"
        putExtra(Intent.EXTRA_SUBJECT, "IBB TV Multi — журнал")
        putExtra(Intent.EXTRA_TEXT, text)
    }
    ctx.startActivity(Intent.createChooser(i, "Надіслати журнал").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
}

@Composable
private fun ResultBar(status: String, text: String) {
    if (status.isEmpty() && text.isEmpty()) return
    val c = when (status) { "OK" -> Ok; "FAIL" -> Err; "" -> Khaki; else -> Warn }
    Row(
        Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(16.dp))
            .background(Panel)
            .border(BorderStroke(1.dp, c), RoundedCornerShape(16.dp))
            .padding(14.dp),
        horizontalArrangement = Arrangement.spacedBy(10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        if (status.isNotEmpty()) Text(
            when (status) { "OK" -> "OK"; "FAIL" -> "ПОМИЛКА"; else -> "НЕ ПІДТВЕРДЖЕНО" },
            color = c, fontWeight = FontWeight.Black, fontSize = 13.sp,
        )
        Text(text, color = TextMain, fontSize = 12.sp, modifier = Modifier.weight(1f))
    }
}

@Composable
private fun LogPanel(log: List<String>, vm: VtxLinkModel) {
    var open by remember { mutableStateOf(false) }
    val ctx = LocalContext.current
    Column(
        Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(16.dp))
            .background(Panel),
    ) {
        Row(
            Modifier
                .fillMaxWidth()
                .clickable { open = !open }
                .padding(14.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text("ЖУРНАЛ (${log.size})", color = Muted, fontSize = 12.sp, fontWeight = FontWeight.Black, letterSpacing = 1.sp, modifier = Modifier.weight(1f))
            Icon(if (open) Icons.Filled.ExpandLess else Icons.Filled.ExpandMore, null, tint = Muted)
        }
        Row(
            Modifier.padding(start = 14.dp, end = 14.dp, bottom = 12.dp),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            LogBtn(Icons.Filled.Share, "НАДІСЛАТИ") { shareText(ctx, vm.logText()) }
            LogBtn(Icons.Filled.ContentCopy, "КОПІЮВАТИ") { copyToClipboard(ctx, vm.logText()) }
        }
        if (open) {
            Column(Modifier.padding(start = 14.dp, end = 14.dp, bottom = 14.dp)) {
                log.takeLast(60).forEach {
                    Text(it, color = Muted, fontSize = 10.sp, fontFamily = FontFamily.Monospace)
                }
            }
        }
    }
}

@Composable
private fun LogBtn(icon: ImageVector, title: String, onClick: () -> Unit) {
    Row(
        Modifier
            .clip(RoundedCornerShape(12.dp))
            .background(Bg)
            .border(BorderStroke(1.dp, Line), RoundedCornerShape(12.dp))
            .clickable { onClick() }
            .padding(horizontal = 12.dp, vertical = 9.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Icon(icon, null, tint = Khaki, modifier = Modifier.size(16.dp))
        Text(title, color = TextMain, fontSize = 11.sp, fontWeight = FontWeight.Black)
    }
}
