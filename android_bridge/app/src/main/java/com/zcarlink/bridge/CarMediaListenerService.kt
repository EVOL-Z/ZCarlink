package com.zcarlink.bridge

import android.content.ComponentName
import android.content.Context
import android.graphics.Bitmap
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.session.MediaController
import android.media.session.MediaSessionManager
import android.media.session.PlaybackState
import android.os.SystemClock
import android.provider.Settings
import android.service.notification.NotificationListenerService
import android.view.KeyEvent

/**
 * 免 Root 实时媒体信息与播放控制服务:
 *   - 授予“通知使用权”后，通过 MediaSessionManager 实时读取 QQ音乐/网易云/酷狗/汽水/小米音乐/Apple Music 等歌名、歌手、专辑封面与进度
 *   - 未授权时也能通过 AudioManager 正常控制播放/暂停/切歌
 */
class CarMediaListenerService : NotificationListenerService() {

    data class MediaSnapshot(
        val title: String,
        val artist: String,
        val album: String,
        val artwork: Bitmap?,
        val isPlaying: Boolean,
        val positionMs: Long,
        val durationMs: Long,
        val sourcePkg: String,
        val hasPermission: Boolean
    )

    companion object {
        @Volatile var isConnected = false
            private set

        fun hasNotificationAccess(context: Context): Boolean {
            return try {
                val flat = Settings.Secure.getString(
                    context.contentResolver,
                    "enabled_notification_listeners"
                ) ?: ""
                flat.contains(context.packageName)
            } catch (_: Throwable) {
                false
            }
        }

        private fun pickActiveController(context: Context): MediaController? {
            if (!hasNotificationAccess(context)) return null
            return try {
                val msm = context.getSystemService(Context.MEDIA_SESSION_SERVICE) as MediaSessionManager
                val comp = ComponentName(context, CarMediaListenerService::class.java)
                val list = msm.getActiveSessions(comp)
                if (list.isEmpty()) return null
                // 优先选正在播放的会话，否则选第一个有元数据的会话
                list.firstOrNull { it.playbackState?.state == PlaybackState.STATE_PLAYING }
                    ?: list.firstOrNull { it.metadata != null }
                    ?: list.first()
            } catch (_: Throwable) {
                null
            }
        }

        fun querySnapshot(context: Context): MediaSnapshot {
            val perm = hasNotificationAccess(context)
            val ctrl = pickActiveController(context)
            if (ctrl == null) {
                return MediaSnapshot(
                    title = if (perm) "当前无媒体播放" else "未开启媒体信息同步",
                    artist = if (perm) "请在手机播放任意音乐 App" else "手机 ZCarlink+ 点「开启歌名/封面显示」",
                    album = "",
                    artwork = null,
                    isPlaying = false,
                    positionMs = 0L,
                    durationMs = 0L,
                    sourcePkg = "",
                    hasPermission = perm
                )
            }
            val meta = ctrl.metadata
            val pb = ctrl.playbackState
            val title = meta?.getString(MediaMetadata.METADATA_KEY_TITLE)
                ?: meta?.getString(MediaMetadata.METADATA_KEY_DISPLAY_TITLE)
                ?: "正在播放"
            val artist = meta?.getString(MediaMetadata.METADATA_KEY_ARTIST)
                ?: meta?.getString(MediaMetadata.METADATA_KEY_ALBUM_ARTIST)
                ?: meta?.getString(MediaMetadata.METADATA_KEY_DISPLAY_SUBTITLE)
                ?: ctrl.packageName
            val album = meta?.getString(MediaMetadata.METADATA_KEY_ALBUM) ?: ""
            val art = meta?.getBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART)
                ?: meta?.getBitmap(MediaMetadata.METADATA_KEY_ART)
                ?: meta?.getBitmap(MediaMetadata.METADATA_KEY_DISPLAY_ICON)
            val playing = (pb?.state == PlaybackState.STATE_PLAYING)
            val duration = meta?.getLong(MediaMetadata.METADATA_KEY_DURATION) ?: 0L
            var pos = pb?.position ?: 0L
            if (playing && pb != null && pb.lastPositionUpdateTime > 0L) {
                val delta = SystemClock.elapsedRealtime() - pb.lastPositionUpdateTime
                pos += (delta * pb.playbackSpeed).toLong()
            }
            if (duration > 0L) pos = pos.coerceIn(0L, duration)
            return MediaSnapshot(
                title = title,
                artist = artist,
                album = album,
                artwork = art,
                isPlaying = playing,
                positionMs = pos.coerceAtLeast(0L),
                durationMs = duration.coerceAtLeast(0L),
                sourcePkg = ctrl.packageName ?: "",
                hasPermission = perm
            )
        }

        fun togglePlayPause(context: Context) {
            val ctrl = pickActiveController(context)
            if (ctrl != null) {
                try {
                    if (ctrl.playbackState?.state == PlaybackState.STATE_PLAYING) {
                        ctrl.transportControls.pause()
                    } else {
                        ctrl.transportControls.play()
                    }
                    return
                } catch (_: Throwable) {}
            }
            dispatchMediaKey(context, KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE)
        }

        fun skipNext(context: Context) {
            val ctrl = pickActiveController(context)
            if (ctrl != null) {
                try {
                    ctrl.transportControls.skipToNext()
                    return
                } catch (_: Throwable) {}
            }
            dispatchMediaKey(context, KeyEvent.KEYCODE_MEDIA_NEXT)
        }

        fun skipPrev(context: Context) {
            val ctrl = pickActiveController(context)
            if (ctrl != null) {
                try {
                    ctrl.transportControls.skipToPrevious()
                    return
                } catch (_: Throwable) {}
            }
            dispatchMediaKey(context, KeyEvent.KEYCODE_MEDIA_PREVIOUS)
        }

        fun adjustVolume(context: Context, up: Boolean) {
            try {
                val am = context.getSystemService(Context.AUDIO_SERVICE) as AudioManager
                am.adjustStreamVolume(
                    AudioManager.STREAM_MUSIC,
                    if (up) AudioManager.ADJUST_RAISE else AudioManager.ADJUST_LOWER,
                    0
                )
            } catch (_: Throwable) {}
        }

        private fun dispatchMediaKey(context: Context, keyCode: Int) {
            try {
                val am = context.getSystemService(Context.AUDIO_SERVICE) as AudioManager
                val now = SystemClock.uptimeMillis()
                am.dispatchMediaKeyEvent(KeyEvent(now, now, KeyEvent.ACTION_DOWN, keyCode, 0))
                am.dispatchMediaKeyEvent(KeyEvent(now, now, KeyEvent.ACTION_UP, keyCode, 0))
            } catch (_: Throwable) {}
        }
    }

    override fun onListenerConnected() {
        super.onListenerConnected()
        isConnected = true
    }

    override fun onListenerDisconnected() {
        isConnected = false
        super.onListenerDisconnected()
    }
}
