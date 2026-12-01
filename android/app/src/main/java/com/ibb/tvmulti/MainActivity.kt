package com.ibb.tvmulti

import android.Manifest
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel

private val Bg = Color(0xFF0E110A)
private val Panel = Color(0xFF181D12)
private val PanelSel = Color(0xFF2A3219)
private val Khaki = Color(0xFFB8A56A)
private val Olive = Color(0xFF5B6B3A)
private val TextMain = Color(0xFFE9E2C8)
private val Muted = Color(0xFF8F8A70)
private val Ok = Color(0xFF8DB36A)
private val Warn = Color(0xFFD9A441)
private val Err = Color(0xFFC65A4A)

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

    // Android 12+ вимагає BLUETOOTH_CONNECT перед доступом до спарених пристроїв
    val permLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.RequestPermission(),
    ) { granted -> if (granted) vm.connect() }

    Column(
        Modifier
            .fillMaxSize()
            .background(Bg)
            .padding(12.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Header(
            connected = ui.connected,
            onConnect = {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                    permLauncher.launch(Manifest.permission.BLUETOOTH_CONNECT)
                } else {
                    vm.connect()
                }
            },
            onDisconnect = { vm.disconnect() },
        )

        VTX_MODELS.forEach { model ->
            VtxCard(
                model = model,
                device = ui.device,
                selected = ui.selectedModel == model.index,
                enabled = ui.connected,
                onClick = { vm.selectVtx(model.index) },
            )
        }

        ControlPanel(vm = vm, ui = ui)

        ResultLine(status = ui.lastStatus, text = ui.lastText)

        LogPanel(lines = ui.log)
    }
}

@Composable
private fun Header(connected: Boolean, onConnect: () -> Unit, onDisconnect: () -> Unit) {
    Row(
        Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text("IBB TV MULTI", color = Khaki, fontWeight = FontWeight.Black, fontSize = 20.sp)
            Text(
                if (connected) "Bluetooth: підключено" else "Bluetooth: немає зв'язку",
                color = if (connected) Ok else Muted,
                fontSize = 13.sp,
            )
        }
        if (connected) {
            OutlinedButton(onClick = onDisconnect) { Text("Відключити") }
        } else {
            Button(onClick = onConnect) { Text("Підключити") }
        }
    }
}

/** Картка одного VTX. Вибір іде один дотиком, без додаткового підтвердження. */
@Composable
private fun VtxCard(
    model: VtxModel,
    device: DeviceState?,
    selected: Boolean,
    enabled: Boolean,
    onClick: () -> Unit,
) {
    val (label, labelColor) = stateLabel(model, device, selected)
    Row(
        Modifier
            .fillMaxWidth()
            .height(72.dp)
            .clip(RoundedCornerShape(12.dp))
            .background(if (selected) PanelSel else Panel)
            .border(
                width = if (selected) 2.dp else 1.dp,
                color = if (selected) Khaki else Olive.copy(alpha = 0.5f),
                shape = RoundedCornerShape(12.dp),
            )
            .clickable(enabled = enabled, onClick = onClick)
            .padding(horizontal = 14.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(
                "${model.index + 1}  ${model.name}",
                color = TextMain,
                fontWeight = FontWeight.Bold,
                fontSize = 16.sp,
            )
            Text(
                "${model.band} · ${if (model.proto == Proto.TRAMP) "IRC Tramp" else "SmartAudio"}",
                color = Muted,
                fontSize = 12.sp,
            )
        }
        Column(horizontalAlignment = Alignment.End) {
            Text(label, color = labelColor, fontWeight = FontWeight.SemiBold, fontSize = 13.sp)
            if (selected && device != null && device.freq > 0) {
                Text("${device.freq} MHz", color = TextMain, fontSize = 13.sp)
            }
        }
    }
}

private fun stateLabel(model: VtxModel, device: DeviceState?, selected: Boolean): Pair<String, Color> {
    if (device == null) return "—" to Muted
    val powered = device.relays.getOrNull(model.index) == '1'
    if (!powered) return "OFF" to Muted
    if (!selected) return "Живлення (не вибрано)" to Warn
    return when (device.state) {
        "CONFIG_CONFIRMED" -> "Підтверджено" to Ok
        "PIT_CONFIRMED_BY_DEVICE" -> "PIT підтверджено" to Ok
        "PIT_REQUESTED_UNVERIFIED" -> "PIT не підтверджено" to Warn
        "POWER_ON_DATA_UNVERIFIED" -> "DATA не підтверджено" to Warn
        "ERROR" -> "Помилка" to Err
        else -> device.state to Muted
    }
}

@Composable
private fun ControlPanel(vm: VtxLinkModel, ui: UiState) {
    val model = VTX_MODELS.getOrNull(ui.selectedModel)
    var freqText by remember { mutableStateOf("") }
    var rawText by remember { mutableStateOf("") }
    val enabled = ui.connected && model != null

    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        // Частота
        Row(verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                value = freqText,
                onValueChange = { freqText = it.filter(Char::isDigit).take(5) },
                label = { Text("Частота, MHz") },
                singleLine = true,
                enabled = enabled,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                modifier = Modifier.weight(1f),
            )
            Spacer(Modifier.width(8.dp))
            Button(
                onClick = { freqText.toIntOrNull()?.let { vm.setFreq(it) } },
                enabled = enabled && freqText.isNotEmpty(),
            ) { Text("Встановити") }
        }
        if (model != null) {
            Text(
                "Діапазон ${model.freqMinMhz}–${model.freqMaxMhz} MHz (програмне обмеження)",
                color = Muted,
                fontSize = 11.sp,
            )
        }

        // Потужність: тільки підтверджені рівні. Непідтверджені — кнопка «Тест».
        if (model != null) {
            val confirmed = ui.confirmedPower[model.index].orEmpty().sorted()
            Row(
                Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                confirmed.forEach { raw ->
                    OutlinedButton(onClick = { vm.setPower(raw) }, enabled = enabled) {
                        Text("Рівень $raw ✓", fontSize = 12.sp)
                    }
                }
                model.powerCandidates
                    .filter { it.raw !in confirmed }
                    .forEach { cand ->
                        OutlinedButton(
                            onClick = { vm.setPower(cand.raw) },
                            enabled = enabled,
                            colors = ButtonDefaults.outlinedButtonColors(contentColor = Warn),
                        ) { Text("Тест ${cand.label}", fontSize = 12.sp) }
                    }
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                OutlinedTextField(
                    value = rawText,
                    onValueChange = { rawText = it.filter(Char::isDigit).take(4) },
                    label = { Text("Raw потужності (тест)") },
                    singleLine = true,
                    enabled = enabled,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    modifier = Modifier.weight(1f),
                )
                Spacer(Modifier.width(8.dp))
                Button(
                    onClick = { rawText.toIntOrNull()?.let { vm.setPower(it) } },
                    enabled = enabled && rawText.isNotEmpty(),
                ) { Text("Тест") }
            }
        }

        // PIT і OFF
        Row(
            Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            OutlinedButton(
                onClick = { vm.pit() },
                enabled = enabled,
                modifier = Modifier.weight(1f).height(48.dp),
            ) { Text("PIT") }
            Button(
                onClick = { vm.offAll() },
                enabled = ui.connected,
                colors = ButtonDefaults.buttonColors(containerColor = Err, contentColor = TextMain),
                modifier = Modifier.weight(1f).height(48.dp),
            ) { Text("OFF — усі", fontWeight = FontWeight.Bold) }
        }
    }
}

@Composable
private fun ResultLine(status: String, text: String) {
    if (status.isEmpty()) return
    val color = when (status) {
        "OK" -> Ok
        "UNVERIFIED" -> Warn
        else -> Err
    }
    Text(
        "$status · $text",
        color = color,
        fontSize = 12.sp,
        fontFamily = FontFamily.Monospace,
        maxLines = 2,
    )
}

@Composable
private fun LogPanel(lines: List<String>) {
    Column(
        Modifier
            .fillMaxWidth()
            .height(120.dp)
            .clip(RoundedCornerShape(8.dp))
            .background(Panel)
            .padding(6.dp),
    ) {
        Text("Журнал", color = Muted, fontSize = 11.sp)
        LazyColumn {
            items(lines.takeLast(80).reversed()) { line ->
                Text(
                    line,
                    color = Muted,
                    fontSize = 10.sp,
                    fontFamily = FontFamily.Monospace,
                )
            }
        }
    }
}
