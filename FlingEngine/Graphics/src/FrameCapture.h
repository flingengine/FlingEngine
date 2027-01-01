#pragma once

#include "FlingTypes.h"
#include "FlingVulkan.h"
#include "FrameSync.h"
#include "Screenshot.h"
#include "Strings/String.h"
#include "Threading/ThreadQueue.h"

#include <atomic>
#include <deque>
#include <memory>
#include <vector>

namespace Fling
{
    class Buffer;
    class CommandRunnable;
    class Swapchain;
    class Thread;

    namespace FrameCapture
    {
        /**
         * Turn the pixels of a copied frame into RGBA8 in place (4 bytes a pixel, rows top to
         * bottom): BGRA formats are swizzled, and alpha is written as opaque (the frame's clear
         * alpha is not meant to be seen). False if t_Format is not 8-bit RGBA or BGRA.
         */
        bool ToRgba(VkFormat t_Format, uint8* t_Pixels, size_t t_Size);

        /**
         * Encode RGBA8 pixels (4 bytes a pixel, rows top to bottom) as PNG bytes. Pure CPU
         * work: the tests call it with no GPU. False if the encoder fails.
         */
        bool EncodePng(uint32 t_Width, uint32 t_Height, const uint8* t_Rgba, String& t_OutPng);

        /** EncodePng, then FlingPaths::SaveFile. */
        bool WritePng(StringView t_Path, uint32 t_Width, uint32 t_Height, const uint8* t_Rgba, String& t_OutError);
    } // namespace FrameCapture

    /**
     * Serves Screenshot::Request for VulkanApp without stalling the frame:
     *
     *  1. RecordCopy (main thread, in the frame): when a request waits, the frame's own command
     *     buffer copies the finished image into a staging buffer, after the render pass. That
     *     is GPU work in the same submit; the CPU does not wait for it.
     *  2. TakeDoneFrames (main thread, after the fence of a frame slot): the copies of the frames
     *     that are done go to the writer thread. Nothing is copied on the main thread.
     *  3. The writer thread converts the pixels, encodes the PNG once, writes each file, and
     *     frees the staging buffer for the next capture.
     *  4. DeliverResults (main thread, next frames): the requests' callbacks.
     *
     * A frame with no request costs one atomic load in RecordCopy and one in DeliverResults.
     * The writer thread and the staging buffers are made on the first capture only.
     *
     * A request always gets the frame that RecordCopy sees it in, never a later one: a run that asks for
     * exact frames (--screenshot-blend) depends on it. So when every staging buffer is in use, RecordCopy
     * waits for the writer. That happens only with captures in many frames one after the other.
     */
    class FrameCapturer
    {
    public:
        FrameCapturer();
        ~FrameCapturer();

        FrameCapturer(const FrameCapturer&) = delete;
        FrameCapturer& operator=(const FrameCapturer&) = delete;

        /**
         * Before anything of a frame is drawn. A request with options gets a frame that no other request
         * shares: this one, if no request without options waits (those must have the very next frame).
         *
         * @return How to draw the frame, or null for a normal one. Valid until the next call. Main thread
         */
        const ScreenshotOptions* BeginFrame();

        /**
         * Record the copy of t_SwapChain's image t_ImageIndex into t_Cmd, outside of a render
         * pass, after everything that draws to it. Takes the waiting requests. Main thread.
         */
        void RecordCopy(VkCommandBuffer t_Cmd, const Swapchain& t_SwapChain, uint32 t_ImageIndex);

        /** Start the writes of the copies whose frames the GPU finished (FrameSync::IsDone). Main thread. */
        void TakeDoneFrames();

        /** The device is idle: start the writes of every copy. Main thread. */
        void TakeAllFrames();

        /** True if a copy waits for its frame to be done on the GPU */
        bool HasRecorded() const { return !m_Recorded.empty(); }

        /** Call the callbacks of the captures that the writer finished. Main thread. */
        void DeliverResults();

        /**
         * Wait for the writer to finish every capture, then DeliverResults: the end of a run
         * (its exit code counts the screenshots), and before the device is destroyed. Main thread.
         */
        void Flush();

        /** Flush, then free the staging buffers. Before the logical device is destroyed. */
        void Release();

    private:
        /** One staging buffer. A frame in flight or the writer owns it while InUse. */
        struct Slot
        {
            std::unique_ptr<Buffer> Staging;
            void* Mapped = nullptr;
            std::atomic<bool> InUse{false};
        };

        /** Take the new requests: m_Plain and m_Own. */
        void SortPending();

        /** The requests for the frame that is drawn now. */
        std::vector<Screenshot::Pending> TakeForThisFrame();

        /** The requests for the next copy. */
        std::vector<Screenshot::Pending> m_Plain;

        /** The requests that each need a frame of their own, in order. */
        std::deque<Screenshot::Pending> m_Own;

        /** The frame that is drawn now is for the first of m_Own. */
        bool m_IsOwnFrame = false;

        /** A copy that RecordCopy recorded, waiting for its frame's fence. */
        struct Recorded
        {
            Slot* Target = nullptr;
            /** The frame whose command buffer has the copy (FrameSync::Frame) */
            uint64 Frame = 0;
            VkExtent2D Extent = {};
            VkFormat Format = VK_FORMAT_UNDEFINED;
            std::vector<Screenshot::Pending> Requests;
        };

        /** A finished request, for the main thread. */
        struct Finished
        {
            Screenshot::Pending Request;
            ScreenshotResult Result;
        };

        /** A free slot. When there are MaxSlots and all are in use, waits until the writer frees one. */
        Slot* AcquireSlot(VkDeviceSize t_Size);

        /** Give the first copy of m_Recorded to the writer thread. */
        void StartWrite();

        /** The writer thread's work for one capture. */
        void Write(Recorded& t_Capture);

        /** Fail t_Requests with t_Error now (main thread). */
        void Fail(std::vector<Screenshot::Pending>& t_Requests, StringView t_Error);

        /**
         * At most this many staging buffers. More than the frames in flight, so that when all are in use at
         * least one is with the writer, which frees it.
         */
        static constexpr size_t MaxSlots = FrameSync::FramesInFlight + 1;

        std::vector<std::unique_ptr<Slot>> m_Slots;

        /** The copies in the frames in flight, oldest first. */
        std::vector<std::shared_ptr<Recorded>> m_Recorded;

        std::shared_ptr<CommandRunnable> m_Writer;
        std::shared_ptr<Thread> m_WriterThread;

        /** Writer thread to main thread. */
        ThreadQueue<Finished> m_Finished;

        /** Items in m_Finished: one atomic load answers "nothing to deliver". */
        std::atomic<int64> m_FinishedCount{0};
    };
} // namespace Fling
