package com.miong.feeder

import com.google.android.gms.tasks.Task
import com.google.firebase.Firebase
import com.google.firebase.auth.auth
import com.google.firebase.database.DataSnapshot
import com.google.firebase.database.DatabaseError
import com.google.firebase.database.ServerValue
import com.google.firebase.database.ValueEventListener
import com.google.firebase.database.database
import kotlinx.coroutines.channels.awaitClose
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.callbackFlow
import java.util.UUID

/** Semua akses Firebase ada di sini. Alat dan app hanya bertukar data lewat /miong/... */
class Repo {
    private val root = Firebase.database.reference.child("miong")

    val uid = MutableStateFlow<String?>(null)
    val authError = MutableStateFlow<String?>(null)

    /** Login anonim otomatis (tanpa layar login). Rules database mewajibkan akun ini. */
    fun signIn() {
        val auth = Firebase.auth
        auth.currentUser?.let { uid.value = it.uid; return }
        auth.signInAnonymously()
            .addOnSuccessListener { uid.value = it.user?.uid }
            .addOnFailureListener { authError.value = it.message ?: "login gagal" }
    }

    private fun <T : Any> value(path: String, cls: Class<T>): Flow<T?> = callbackFlow<T?> {
        val ref = root.child(path)
        val l = object : ValueEventListener {
            override fun onDataChange(s: DataSnapshot) { trySend(s.getValue(cls)) }
            override fun onCancelled(e: DatabaseError) { close(e.toException()) }
        }
        ref.addValueEventListener(l)
        awaitClose { ref.removeEventListener(l) }
    }

    fun status(): Flow<Status?> = value("status", Status::class.java)
    fun config(): Flow<Config?> = value("config", Config::class.java)
    fun ack(): Flow<Ack?> = value("ack", Ack::class.java)

    /** 60 kejadian terakhir, terbaru di atas. Kunci push() berurutan waktu, jadi tidak perlu index. */
    fun history(): Flow<List<Hist>> = callbackFlow<List<Hist>> {
        val q = root.child("history").orderByKey().limitToLast(60)
        val l = object : ValueEventListener {
            override fun onDataChange(s: DataSnapshot) {
                trySend(s.children.mapNotNull { it.getValue(Hist::class.java) }.reversed())
            }
            override fun onCancelled(e: DatabaseError) { close(e.toException()) }
        }
        q.addValueEventListener(l)
        awaitClose { q.removeEventListener(l) }
    }

    /** type: "feed" atau "reset". Mengembalikan id perintah untuk mencocokkan jawaban di /ack. */
    fun sendCommand(type: String): String {
        val id = UUID.randomUUID().toString().take(8)
        root.child("command").setValue(mapOf("id" to id, "type" to type, "ts" to ServerValue.TIMESTAMP))
        return id
    }

    fun saveConfig(c: Config): Task<Void> = root.child("config").setValue(
        mapOf(
            "portionG" to c.portionG,
            "cooldownMin" to c.cooldownMin,
            "maxPerDay" to c.maxPerDay,
            "quietFrom" to c.quietFrom,
            "quietTo" to c.quietTo,
            "volume" to c.volume,
            "schedule" to c.schedule,
        )
    )
}
