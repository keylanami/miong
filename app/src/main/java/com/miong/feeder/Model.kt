package com.miong.feeder

// Semua properti punya nilai awal: Firebase butuh konstruktor tanpa argumen, dan kunci yang belum ada di
// database tetap memakai nilai awal ini. Nama properti = nama kunci di database (lihat database.rules.json).

/** Ditulis alat tiap ±10 detik di /miong/status. */
data class Status(
    var state: String = "",           // siap | dispensing | macet
    var weightG: Double = 0.0,
    var feedsToday: Long = 0,
    var maxPerDay: Long = 0,
    var lastFeedMs: Long = 0,         // 0 = belum diketahui (RTC tidak ada)
    var rssi: Long = 0,
    var uptimeS: Long = 0,
    var scaleOk: Boolean = true,
    var rtcOk: Boolean = true,
    var soundOk: Boolean = true,
    var updatedAt: Long = 0,          // jam server saat alat menulis
    var fw: String = "",
)

/** Ditulis app di /miong/config, dibaca dan disimpan alat (di flash, jadi tetap dipakai saat offline). */
data class Config(
    var portionG: Double = 20.0,
    var cooldownMin: Long = 120,
    var maxPerDay: Long = 6,
    var quietFrom: Long = 22,
    var quietTo: Long = 6,
    var volume: Long = 40,
    var schedule: String = "07:00,18:00",   // "HH:MM,HH:MM", maksimal 4
)

/** Jawaban alat untuk perintah terakhir di /miong/ack. */
data class Ack(
    var id: String = "",
    var result: String = "",
)

/** Satu kejadian makan di /miong/history/{id}. */
data class Hist(
    var tsMs: Long = 0,
    var source: String = "",          // kucing | jadwal | manual | app
    var targetG: Double = 0.0,
    var actualG: Double = 0.0,
    var result: String = "",          // ok | macet
)
