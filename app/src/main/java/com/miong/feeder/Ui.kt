package com.miong.feeder

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TimePicker
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.material3.rememberTimePickerState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewmodel.compose.viewModel
import kotlinx.coroutines.delay
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.max
import kotlin.math.roundToLong

@Composable
fun MiongTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = if (isSystemInDarkTheme()) darkColorScheme() else lightColorScheme(),
        content = content,
    )
}

@Composable
fun MiongApp(vm: MainViewModel = viewModel()) {
    var tab by rememberSaveable { mutableIntStateOf(0) }
    val uid by vm.uid.collectAsStateWithLifecycle()
    val authError by vm.authError.collectAsStateWithLifecycle()
    val error by vm.error.collectAsStateWithLifecycle()
    val tabs = listOf("Status" to "🐱", "Jadwal" to "⏰", "Riwayat" to "📜")

    Scaffold(
        bottomBar = {
            NavigationBar {
                tabs.forEachIndexed { i, (label, emoji) ->
                    NavigationBarItem(
                        selected = tab == i,
                        onClick = { tab = i },
                        icon = { Text(emoji) },
                        label = { Text(label) },
                    )
                }
            }
        },
    ) { pad ->
        Column(Modifier.padding(pad).fillMaxSize()) {
            error?.let {
                // Paling sering: "Permission denied" = rules belum dipasang / Anonymous Auth belum aktif.
                Text("Error database: $it", color = MaterialTheme.colorScheme.error, modifier = Modifier.padding(16.dp, 8.dp))
            }
            when {
                authError != null -> Message("Login anonim gagal: $authError\n\nAktifkan Authentication > Anonymous di Firebase console, lalu buka app lagi.")
                uid == null -> Message("Menyambung ke Firebase…")
                tab == 0 -> StatusScreen(vm)
                tab == 1 -> ConfigScreen(vm)
                else -> HistoryScreen(vm)
            }
        }
    }
}

@Composable
private fun Message(text: String) {
    Box(Modifier.fillMaxSize().padding(24.dp), contentAlignment = Alignment.Center) { Text(text) }
}

private fun ago(ms: Long, now: Long): String {
    val s = max(0L, (now - ms) / 1000)
    return when {
        s < 60 -> "$s dtk lalu"
        s < 3600 -> "${s / 60} mnt lalu"
        s < 86400 -> "${s / 3600} jam lalu"
        else -> "${s / 86400} hari lalu"
    }
}

@Composable
fun StatusScreen(vm: MainViewModel) {
    val st by vm.status.collectAsStateWithLifecycle()
    val ack by vm.ackText.collectAsStateWithLifecycle()
    var confirm by remember { mutableStateOf(false) }
    // Status hanya berubah tiap ±10 detik; jam ini membuat "offline" tetap terdeteksi saat alat berhenti menulis.
    val now by produceState(System.currentTimeMillis()) {
        while (true) { delay(5_000); value = System.currentTimeMillis() }
    }

    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
    ) {
        val s = st
        if (s == null) {
            Card(Modifier.fillMaxWidth()) {
                Text(
                    "Belum ada status dari alat. Pastikan firmware memakai USE_CLOUD 1, alat terhubung WiFi, dan rules database sudah dipasang.",
                    Modifier.padding(16.dp),
                )
            }
            return@Column
        }
        val online = s.updatedAt > 0 && now - s.updatedAt < 45_000
        Card(Modifier.fillMaxWidth()) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                Text(
                    if (online) "● Alat online" else "● Alat offline (terakhir ${ago(s.updatedAt, now)})",
                    color = if (online) Color(0xFF2E7D32) else MaterialTheme.colorScheme.error,
                    fontWeight = FontWeight.Medium,
                )
                Text("%.1f g".format(s.weightG), fontSize = 48.sp, fontWeight = FontWeight.Bold)
                Text("berat di mangkuk")
                Text(
                    when (s.state) {
                        "siap" -> "Siap"
                        "dispensing" -> "Sedang mengeluarkan makanan…"
                        "macet" -> "MACET: cek hopper atau gate"
                        else -> s.state
                    },
                    fontWeight = FontWeight.Medium,
                )
            }
        }
        Card(Modifier.fillMaxWidth()) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text("Makan hari ini: ${s.feedsToday} dari ${s.maxPerDay}")
                Text("Makan terakhir: " + if (s.lastFeedMs > 0) ago(s.lastFeedMs, now) else "belum diketahui")
                Text("Sinyal WiFi alat: ${s.rssi} dBm")
                if (!s.scaleOk) Text("Load cell error: cek kabel DT/SCK", color = MaterialTheme.colorScheme.error)
                if (!s.rtcOk) Text("RTC tidak terbaca: jadwal otomatis tidak jalan", color = MaterialTheme.colorScheme.error)
                if (!s.soundOk) Text("Speaker error: cek MAX98357A", color = MaterialTheme.colorScheme.error)
            }
        }
        Button(onClick = { confirm = true }, enabled = online && s.state == "siap", modifier = Modifier.fillMaxWidth()) {
            Text("Kasih makan sekarang")
        }
        if (s.state == "macet") {
            OutlinedButton(onClick = { vm.resetError() }, modifier = Modifier.fillMaxWidth()) { Text("Reset status macet") }
        }
        ack?.let { Text("Jawaban alat: $it") }
        Text(
            "Feed dari app tetap mengikuti kuota harian dan aturan mangkuk di alat (mangkuk harus kosong).",
            style = MaterialTheme.typography.bodySmall,
        )
    }

    if (confirm) {
        AlertDialog(
            onDismissRequest = { confirm = false },
            title = { Text("Kasih makan sekarang?") },
            text = { Text("Alat akan membuka gate dan memanggil kucing.") },
            confirmButton = { TextButton(onClick = { confirm = false; vm.feed() }) { Text("Ya") } },
            dismissButton = { TextButton(onClick = { confirm = false }) { Text("Batal") } },
        )
    }
}

@Composable
private fun SliderRow(
    label: String,
    value: Float,
    range: ClosedFloatingPointRange<Float>,
    steps: Int,
    show: (Float) -> String,
    onChange: (Long) -> Unit,
) {
    Column {
        Text("$label: ${show(value)}")
        Slider(
            value = value.coerceIn(range),
            onValueChange = { onChange(it.roundToLong()) },
            valueRange = range,
            steps = steps,
        )
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun TimeDialog(onDismiss: () -> Unit, onOk: (String) -> Unit) {
    val state = rememberTimePickerState(initialHour = 7, initialMinute = 0, is24Hour = true)
    AlertDialog(
        onDismissRequest = onDismiss,
        confirmButton = { TextButton(onClick = { onOk("%02d:%02d".format(state.hour, state.minute)) }) { Text("OK") } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("Batal") } },
        text = { TimePicker(state = state) },
    )
}

@Composable
fun ConfigScreen(vm: MainViewModel) {
    val remote by vm.config.collectAsStateWithLifecycle()
    val msg by vm.saveMsg.collectAsStateWithLifecycle()
    val uid by vm.uid.collectAsStateWithLifecycle()
    var draft by remember(remote) { mutableStateOf(remote ?: Config()) }
    var picker by remember { mutableStateOf(false) }
    val times = draft.schedule.split(",").map { it.trim() }.filter { it.isNotEmpty() }

    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        if (remote == null) {
            Text("Belum ada pengaturan di database. Ini nilai awal; tekan Simpan untuk membuatnya.", style = MaterialTheme.typography.bodySmall)
        }
        Text("Jam makan terjadwal", fontWeight = FontWeight.Bold)
        times.forEach { t ->
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(t, Modifier.weight(1f), fontSize = 22.sp)
                TextButton(onClick = { draft = draft.copy(schedule = times.filter { it != t }.joinToString(",")) }) { Text("Hapus") }
            }
        }
        OutlinedButton(onClick = { picker = true }, enabled = times.size < 4) { Text("Tambah jam (maks 4)") }

        Text("Porsi dan batas", fontWeight = FontWeight.Bold, modifier = Modifier.padding(top = 12.dp))
        SliderRow("Porsi per makan", draft.portionG.toFloat(), 5f..60f, 54, { "${it.toInt()} g" }) { draft = draft.copy(portionG = it.toDouble()) }
        SliderRow("Kuota makan per hari", draft.maxPerDay.toFloat(), 1f..20f, 18, { "${it.toInt()}x" }) { draft = draft.copy(maxPerDay = it) }
        SliderRow("Jeda minimal (sensor kucing)", draft.cooldownMin.toFloat(), 0f..480f, 47, { "${it.toInt()} menit" }) { draft = draft.copy(cooldownMin = it) }

        Text("Suara", fontWeight = FontWeight.Bold, modifier = Modifier.padding(top = 12.dp))
        SliderRow("Volume", draft.volume.toFloat(), 0f..100f, 19, { "${it.toInt()}%" }) { draft = draft.copy(volume = it) }
        SliderRow("Jam tenang mulai", draft.quietFrom.toFloat(), 0f..23f, 22, { "%02d:00".format(it.toInt()) }) { draft = draft.copy(quietFrom = it) }
        SliderRow("Jam tenang selesai", draft.quietTo.toFloat(), 0f..23f, 22, { "%02d:00".format(it.toInt()) }) { draft = draft.copy(quietTo = it) }
        Text("Saat jam tenang, suara panggil dan senang dimatikan. Alarm macet tetap bunyi.", style = MaterialTheme.typography.bodySmall)

        Button(onClick = { vm.saveConfig(draft) }, modifier = Modifier.fillMaxWidth().padding(top = 8.dp)) { Text("Simpan ke alat") }
        msg?.let { Text(it) }

        Text("ID app ini (untuk membatasi akses di rules, lihat FIREBASE_SETUP.md):", style = MaterialTheme.typography.bodySmall, modifier = Modifier.padding(top = 16.dp))
        SelectionContainer { Text(uid ?: "-", style = MaterialTheme.typography.bodySmall) }
    }

    if (picker) {
        TimeDialog(onDismiss = { picker = false }) { t ->
            picker = false
            draft = draft.copy(schedule = (times + t).distinct().sorted().take(4).joinToString(","))
        }
    }
}

private fun sourceLabel(s: String) = when (s) {
    "kucing" -> "Kucing lewat sensor"
    "jadwal" -> "Jadwal"
    "manual" -> "Manual (serial)"
    "app" -> "Dari app"
    else -> s
}

@Composable
fun HistoryScreen(vm: MainViewModel) {
    val list by vm.history.collectAsStateWithLifecycle()
    val fmt = remember { SimpleDateFormat("EEE d MMM, HH:mm", Locale.forLanguageTag("id-ID")) }
    if (list.isEmpty()) {
        Message("Belum ada riwayat makan.")
        return
    }
    LazyColumn(
        Modifier.fillMaxSize(),
        contentPadding = PaddingValues(16.dp),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        items(list) { h ->
            val ok = h.result == "ok"
            Card(Modifier.fillMaxWidth()) {
                Row(Modifier.padding(12.dp), verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text(fmt.format(Date(h.tsMs)), fontWeight = FontWeight.Medium)
                        Text(sourceLabel(h.source), style = MaterialTheme.typography.bodySmall)
                    }
                    Text(
                        if (ok) "%.1f g".format(h.actualG) else "MACET",
                        color = if (ok) Color.Unspecified else MaterialTheme.colorScheme.error,
                        fontWeight = FontWeight.Bold,
                    )
                }
            }
        }
    }
}
