package com.unspektrawesome.dsp

import android.content.Context
import android.hardware.HardwareBuffer
import com.unspektrawesome.diagnostics.InternalLogRecorder
import java.io.File
import java.io.FileNotFoundException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import java.nio.file.StandardCopyOption

/** Access to the Hexagon DSP. The DSP library ships as an asset and is copied to private storage at startup. */
object HexagonDsp {
    private const val ASSET = "dsp/libunspektra_dsp_skel.so"

    /** Native burst frame coder backed by the DSP, or 0 when the DSP library is not installed. */
    @Volatile var burstCoder = 0L
        private set

    /** Native renderer of saved RAW previews backed by the DSP, or 0 when the DSP library is not installed. */
    @Volatile var previewRenderer = 0L
        private set

    /** Native frame matcher of the multi-frame merge backed by the DSP, or 0 when the DSP library is not installed. */
    @Volatile var frameAligner = 0L
        private set

    /** Native pairing of panorama features backed by the DSP, or 0 when the DSP library is not installed. */
    @Volatile var featureMatcher = 0L
        private set

    /**
     * Installs the DSP library so the camera renderer can use the DSP, then checks in the background that
     * the DSP runs it. The check result goes to the app log.
     */
    fun install(context: Context) {
        val application = context.applicationContext
        val directory = try {
            installLibrary(application)
        } catch (error: Exception) {
            InternalLogRecorder.warning("HexagonDsp", "install failed: ${error.message}")
            return
        }
        if (directory == null) {
            InternalLogRecorder.event("HexagonDsp", "DSP library not bundled")
            return
        }
        nativeConfigure(directory.absolutePath)
        burstCoder = nativeBurstCoder()
        previewRenderer = nativePreviewRenderer()
        frameAligner = nativeFrameAligner()
        featureMatcher = nativeFeatureMatcher()
        Thread({ nativeSelfTest() }, "hexagon-dsp-check").start()
    }

    private fun installLibrary(context: Context): File? {
        val bundled = try {
            context.assets.open(ASSET).use { it.readBytes() }
        } catch (_: FileNotFoundException) {
            return null
        }
        val directory = File(context.noBackupFilesDir, "dsp").apply { mkdirs() }
        val target = File(directory, File(ASSET).name)
        if (!target.isFile || !target.readBytes().contentEquals(bundled)) {
            val temporary = File.createTempFile("dsp", null, directory)
            temporary.writeBytes(bundled)
            Files.move(temporary.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
        }
        return directory
    }

    @JvmStatic private external fun nativeConfigure(libraryDirectory: String)
    @JvmStatic private external fun nativeSelfTest(): String
    @JvmStatic private external fun nativeBurstCoder(): Long
    @JvmStatic private external fun nativePreviewRenderer(): Long
    @JvmStatic private external fun nativeFrameAligner(): Long
    @JvmStatic private external fun nativeFeatureMatcher(): Long

    /** Memory the DSP reads without copies, or null when the DSP is unavailable. */
    fun allocateShared(bytes: Int): ByteBuffer? =
        if (burstCoder != 0L) nativeAllocateShared(bytes)?.order(ByteOrder.nativeOrder()) else null

    /** Frees memory from [allocateShared]. */
    fun releaseShared(buffer: ByteBuffer) = nativeReleaseShared(buffer)

    /**
     * Copies [rows] rows of a camera plane into closely packed rows of [destination] on the DSP, in a gap between
     * the viewfinder's frame jobs. Returns [ROWS_COPIED], or [ROWS_LEFT] when the caller has to copy them itself:
     * the DSP is unavailable or stays busy, or [destination] does not come from [allocateShared].
     * [ROWS_MEMORY_REFUSED] also leaves the copy to the caller: the DSP could not reach the memory, usually because
     * its address space is full. With [whenIdle] the copy does not wait for a gap and is left to the caller while a
     * viewfinder job runs, for callers that cannot wait.
     */
    fun copyRows(hardwareBuffer: HardwareBuffer, source: ByteBuffer, destination: ByteBuffer, rowBytes: Int, rows: Int,
                 stride: Int, whenIdle: Boolean = false): Int =
        if (burstCoder == 0L) ROWS_LEFT else nativeCopyRows(hardwareBuffer, source, destination, rowBytes, rows, stride, whenIdle)

    /**
     * Like [copyRows], for a plane of two-byte samples that [destination] keeps as RAW10 or RAW12 rows of [width]
     * samples ([format] is the [com.unspektrawesome.camera.RawFormat] ordinal).
     */
    fun packRows(hardwareBuffer: HardwareBuffer, source: ByteBuffer, destination: ByteBuffer, width: Int, rows: Int,
                 stride: Int, format: Int, whenIdle: Boolean = false): Int =
        if (burstCoder == 0L) ROWS_LEFT else nativePackRows(hardwareBuffer, source, destination, width, rows, stride, format, whenIdle)

    const val ROWS_COPIED = 0
    const val ROWS_LEFT = 1
    const val ROWS_MEMORY_REFUSED = 2

    @JvmStatic private external fun nativeAllocateShared(bytes: Int): ByteBuffer?
    @JvmStatic private external fun nativeReleaseShared(buffer: ByteBuffer)
    @JvmStatic private external fun nativeCopyRows(hardwareBuffer: HardwareBuffer, source: ByteBuffer, destination: ByteBuffer,
                                                   rowBytes: Int, rows: Int, stride: Int, whenIdle: Boolean): Int
    @JvmStatic private external fun nativePackRows(hardwareBuffer: HardwareBuffer, source: ByteBuffer, destination: ByteBuffer,
                                                   width: Int, rows: Int, stride: Int, format: Int, whenIdle: Boolean): Int
}
