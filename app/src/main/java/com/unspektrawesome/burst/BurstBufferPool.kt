package com.unspektrawesome.burst

import android.os.SharedMemory
import com.unspektrawesome.dsp.HexagonDsp
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Frames for the DSP burst coder can live in memory the DSP reads without copies when [dspShared] is set.
 *
 * The DSP reaches shared memory through an address window whose size depends on the phone. When it refuses a
 * buffer, the pool keeps no more shared memory than the DSP could reach at that point and takes ordinary memory
 * beyond it, which the caller fills itself. Shared buffers are reused before ordinary ones.
 */
internal class BurstBufferPool(private var limit: Long, private val dspShared: Boolean = false) : AutoCloseable {
    private val free = ArrayDeque<Storage>()
    private var generation = 0L
    private var closed = false
    @Volatile var allocatedBytes = 0L
        private set
    private var sharedBytes = 0L
    private var sharedLimit = Long.MAX_VALUE
    val inUseBytes: Long @Synchronized get() = allocatedBytes - free.sumOf { it.pixels.capacity().toLong() }

    @Synchronized fun resize(bytes: Long) {
        limit = bytes.coerceAtLeast(0)
        while (free.isNotEmpty() && allocatedBytes > limit) dispose(free.removeFirst())
    }

    @Synchronized fun trimUnused(bytes: Long) {
        var unused = free.sumOf { it.pixels.capacity().toLong() }
        while (free.isNotEmpty() && unused > bytes) {
            val storage = free.removeFirst()
            unused -= storage.pixels.capacity()
            dispose(storage)
        }
    }

    @Synchronized fun acquire(size: Int): Lease? {
        require(size > 0)
        if (closed) return null
        free.removeAll { storage -> (storage.pixels.capacity() != size).also { if (it) dispose(storage) } }
        val reused = free.firstOrNull { it.memory == null } ?: free.firstOrNull()
        if (reused != null) {
            free.remove(reused)
            return Lease(reused, ::recycle, ::refuse)
        }
        if (allocatedBytes + size > limit) return null
        val shared = if (dspShared && sharedBytes + size <= sharedLimit) HexagonDsp.allocateShared(size) else null
        if (shared != null) {
            allocatedBytes += size
            sharedBytes += size
            return Lease(Storage(null, shared, generation), ::recycle, ::refuse)
        }
        val memory = SharedMemory.create("burst-history", size)
        val pixels = try { memory.mapReadWrite().order(ByteOrder.nativeOrder()) }
            catch (error: Throwable) { memory.close(); throw error }
        allocatedBytes += size
        return Lease(Storage(memory, pixels, generation), ::recycle, ::refuse)
    }

    /** The DSP could not reach [storage]: it is given up when released, and shared memory stays below it. */
    @Synchronized private fun refuse(storage: Storage) {
        if (storage.memory != null || storage.refused) return
        storage.refused = true
        sharedLimit = minOf(sharedLimit, sharedBytes - storage.pixels.capacity())
    }

    @Synchronized fun reset() {
        generation++
        free.forEach(::dispose)
        free.clear()
    }

    @Synchronized override fun close() {
        closed = true
        reset()
    }

    @Synchronized private fun recycle(storage: Storage) {
        if (closed || storage.refused || storage.generation != generation || allocatedBytes > limit) dispose(storage)
        // An ordinary buffer is not kept while a shared one waits: the shared one is taken first.
        else if (storage.memory != null && free.any { it.memory == null && it.pixels.capacity() == storage.pixels.capacity() })
            dispose(storage)
        else free.addLast(storage)
    }

    private fun dispose(storage: Storage) {
        allocatedBytes -= storage.pixels.capacity()
        if (storage.memory == null) sharedBytes -= storage.pixels.capacity()
        val memory = storage.memory ?: return HexagonDsp.releaseShared(storage.pixels)
        try { SharedMemory.unmap(storage.pixels) } finally { memory.close() }
    }

    internal class Storage(val memory: SharedMemory?, val pixels: ByteBuffer, val generation: Long) {
        var refused = false
    }

    internal class Lease internal constructor(
        private val storage: Storage,
        private val release: (Storage) -> Unit,
        private val refuse: (Storage) -> Unit,
    ) : AutoCloseable {
        val pixels: ByteBuffer get() = storage.pixels
        private val closed = AtomicBoolean()
        /** Reports that the DSP could not reach this memory, so the caller filled it itself. */
        fun refusedByDsp() { if (!closed.get()) refuse(storage) }
        override fun close() { if (closed.compareAndSet(false, true)) release(storage) }
    }
}
