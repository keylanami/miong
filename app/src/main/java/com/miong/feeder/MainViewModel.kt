package com.miong.feeder

import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.catch
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.filterNotNull
import kotlinx.coroutines.flow.flatMapLatest
import kotlinx.coroutines.flow.stateIn

@OptIn(ExperimentalCoroutinesApi::class)
class MainViewModel : ViewModel() {
    private val repo = Repo()

    val uid: StateFlow<String?> = repo.uid
    val authError: StateFlow<String?> = repo.authError
    val error = MutableStateFlow<String?>(null)
    val saveMsg = MutableStateFlow<String?>(null)
    private val pendingId = MutableStateFlow<String?>(null)

    private fun <T> Flow<T>.share(initial: T): StateFlow<T> =
        catch { error.value = it.message }
            .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), initial)

    // Listener baru dipasang setelah login anonim selesai, karena rules mewajibkan login.
    val status: StateFlow<Status?> = uid.filterNotNull().flatMapLatest { repo.status() }.share(null)
    val config: StateFlow<Config?> = uid.filterNotNull().flatMapLatest { repo.config() }.share(null)
    val history: StateFlow<List<Hist>> = uid.filterNotNull().flatMapLatest { repo.history() }.share(emptyList())
    private val ack: Flow<Ack?> = uid.filterNotNull().flatMapLatest { repo.ack() }

    /** Jawaban alat untuk perintah yang baru saja kita kirim (null kalau belum ada). */
    val ackText: StateFlow<String?> = combine(ack, pendingId) { a, id ->
        if (id != null && a != null && a.id == id) a.result else null
    }.share(null)

    init { repo.signIn() }

    fun feed() { pendingId.value = repo.sendCommand("feed") }
    fun resetError() { pendingId.value = repo.sendCommand("reset") }

    fun saveConfig(c: Config) {
        saveMsg.value = null
        repo.saveConfig(c)
            .addOnSuccessListener { saveMsg.value = "Tersimpan. Alat menerapkannya dalam ±20 detik, setelah selesai dispensing." }
            .addOnFailureListener { saveMsg.value = "Gagal menyimpan: ${it.message}" }
    }
}
