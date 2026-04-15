#include "ndimainwindow.h"
#include <QWidget>
#include <QMessageBox>
#include <QImage>
#include <QPixmap>
#include <QAudioSink>
#include <QMediaDevices>
#include <QAudioFormat>
#include <QThread>

VideoFrameWorker::VideoFrameWorker(NDIMainWindow *mainWindow, NDIlib_recv_instance_t &receiver)
    : mainWindow(mainWindow), receiver(receiver), keepRunning(true)
{
}

void VideoFrameWorker::process()
{
    while (keepRunning) { // Check the flag in the processing loop
        NDIlib_video_frame_v2_t videoFrame;
        NDIlib_audio_frame_v3_t audioFrame;
        NDIlib_metadata_frame_t metadataFrame;

        // Use the specific receiver instance
        if (!receiver) {
            QThread::msleep(10); // Sleep for 10 ms and skip processing
            continue;
        }

        // Capture the frame
        NDIlib_frame_type_e return_type = NDIlib_recv_capture_v3(
            receiver, &videoFrame, &audioFrame, &metadataFrame, 1000);

        // Process the captured frame
        switch (return_type) {
            case NDIlib_frame_type_video:
                {
                    // PERF: The receiver is configured to deliver BGRA/BGRX so the NDI
                    // SDK performs the UYVY→BGRA conversion internally with SIMD.
                    // We wrap the buffer zero-copy, scale it DOWN in this worker thread
                    // (not the UI thread), then emit only the small display-ready image.
                    // This eliminates both the full-res memory copy across threads and
                    // the heavy SmoothTransformation on the main thread.
                    QImage::Format fmt = QImage::Format_Invalid;
                    if (videoFrame.FourCC == NDIlib_FourCC_video_type_BGRA ||
                        videoFrame.FourCC == NDIlib_FourCC_video_type_BGRX) {
                        fmt = QImage::Format_ARGB32;
                    } else if (videoFrame.FourCC == NDIlib_FourCC_type_UYVY) {
                        // Fallback: sender ignored our color format request — use
                        // the existing software converter.
                        QImage fallback = mainWindow->convertUYVYToRGB32(videoFrame);
                        if (!fallback.isNull()) {
                            QImage scaled = fallback.scaled(640, 360, Qt::KeepAspectRatio,
                                                            Qt::FastTransformation);
                            emit frameReady(scaled);
                        }
                        NDIlib_recv_free_video_v2(receiver, &videoFrame);
                        break;
                    }

                    if (fmt != QImage::Format_Invalid) {
                        // Zero-copy wrap — NDI buffer is valid until free is called below
                        QImage raw(videoFrame.p_data,
                                   videoFrame.xres, videoFrame.yres,
                                   videoFrame.line_stride_in_bytes, fmt);
                        // Scale to display size in worker thread; FastTransformation
                        // uses bilinear (hardware-friendly) instead of bicubic.
                        // convertToFormat ensures alpha=0xFF so setPixmap is clean.
                        QImage scaled = raw.scaled(640, 360, Qt::KeepAspectRatio,
                                                   Qt::FastTransformation)
                                           .convertToFormat(QImage::Format_RGB32);
                        emit frameReady(scaled);
                    }
                    NDIlib_recv_free_video_v2(receiver, &videoFrame);
                }
                break;

            case NDIlib_frame_type_audio:
                {
                    // FIX: Each worker owns its own audioSink/audioDevice.
                    // Copy the parameters needed before crossing thread boundary.
                    if (!audioSink || !audioDevice) {
                        int sampleRate  = audioFrame.sample_rate;
                        int numChannels = audioFrame.no_channels;
                        QMetaObject::invokeMethod(mainWindow, [this, sampleRate, numChannels]() {
                            mainWindow->InitializeAudio(sampleRate, numChannels, audioSink, audioDevice);
                        }, Qt::BlockingQueuedConnection);
                    }

                    if (audioDevice) {
                        int bytesToWrite = audioFrame.no_samples * audioFrame.no_channels * sizeof(float);
                        audioDevice->write(reinterpret_cast<const char*>(audioFrame.p_data), bytesToWrite);
                    }

                    NDIlib_recv_free_audio_v3(receiver, &audioFrame);
                }
                break;

            case NDIlib_frame_type_metadata:
                {
                    NDIlib_recv_free_metadata(receiver, &metadataFrame);
                }
                break;

            case NDIlib_frame_type_status_change:
                {
                    printf("Status change received.\n");
                }
                break;

            case NDIlib_frame_type_none:
                {
                    printf("No data received.\n");
                }
                break;
        }

        // PERF: No sleep here. NDIlib_recv_capture_v3 already blocks (up to 1000ms)
        // waiting for the next frame — adding an extra sleep caps throughput and
        // accumulates latency, especially visible on WiFi with bursty delivery.
    }
}

void VideoFrameWorker::stopProcessing()
{
    // FIX: Just set the flag. Sleeping here blocks the very thread we are trying
    // to stop (the caller joins it immediately after via thread->wait()).
    keepRunning = false;
}

NDIMainWindow::NDIMainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    ndiReceiverCH1 = nullptr;
    ndiReceiverCH2 = nullptr;
    ndiFinder      = nullptr;
    ndiSources     = nullptr;
    ndiSourceCount = 0;
    videoWorkerCH1 = nullptr;
    videoWorkerCH2 = nullptr;
    videoThreadCH1 = nullptr;
    videoThreadCH2 = nullptr;

    ui.setupUi(this);

    connect(ui.btnOK, &QPushButton::clicked, this, &NDIMainWindow::onBtnCloseClicked);
    connect(ui.btnReceive, &QPushButton::clicked, this, &NDIMainWindow::onBtnReceiveClicked);

    // Initialize NDI
    if (!NDIlib_initialize()) {
        QMessageBox::critical(this, "Error", "Failed to initialize NDI.");
        return;
    }

    // Discover NDI sources initially
    InitNDISources();
    DiscoverNDISources();

    // Create and start the source discovery worker in a separate thread
    discoveryThread = new QThread(this);
    discoveryWorker = new SourceDiscoveryWorker(this);
    discoveryWorker->moveToThread(discoveryThread);

    connect(discoveryThread, &QThread::started, discoveryWorker, &SourceDiscoveryWorker::startDiscovery);
    connect(this, &NDIMainWindow::destroyed, discoveryWorker, &SourceDiscoveryWorker::stopDiscovery);
    connect(this, &NDIMainWindow::destroyed, discoveryThread, &QThread::quit);
    connect(discoveryThread, &QThread::finished, discoveryWorker, &QObject::deleteLater);
    connect(discoveryThread, &QThread::finished, discoveryThread, &QObject::deleteLater);

    discoveryThread->start();
}

NDIMainWindow::~NDIMainWindow()
{
    qDebug() << "~NDIMainWindow() called";

    // Stop the discovery thread
    if (discoveryThread->isRunning()) {
        QMetaObject::invokeMethod(discoveryWorker, "stopDiscovery", Qt::QueuedConnection); // Stop the timer in the worker thread
        discoveryThread->quit();
        discoveryThread->wait();
    }

    // No need to delete videoWorkerCH1 or videoThreadCH1 manually
    // They're already deleted via signal-slot mechanism

    // Clean up NDI receivers
    if (ndiReceiverCH1) {
        videoWorkerCH1->stopProcessing(); // Stop the worker thread
        if (videoThreadCH1 && videoThreadCH1->isRunning()) {
            videoThreadCH1->quit();
            videoThreadCH1->wait();  // Ensure thread stops
        }

        NDIlib_recv_destroy(ndiReceiverCH1);
        ndiReceiverCH1 = nullptr;
    }
    if (ndiReceiverCH2) {
        videoWorkerCH2->stopProcessing(); // Stop the worker thread
        if (videoThreadCH2 && videoThreadCH2->isRunning()) {
            videoThreadCH2->quit();
            videoThreadCH2->wait();  // Ensure thread stops
        }
        NDIlib_recv_destroy(ndiReceiverCH2);
        ndiReceiverCH2 = nullptr;
    }

    // Clean up NDI finder
    if (ndiFinder) {
        NDIlib_find_destroy(ndiFinder);
        ndiFinder = nullptr;
    }

    // Audio sinks are owned by each VideoFrameWorker and cleaned up via deleteLater
    // when their threads finish.

    NDIlib_destroy();
}

void NDIMainWindow::onBtnCloseClicked() 
{
    //QMessageBox::information(this, "Hello", "CloseButton Clicked! Closing the window");
    close();
}

void NDIMainWindow::onBtnReceiveClicked() 
{

}

// FIX: Updated signature passes sink/device by reference so each VideoFrameWorker
// gets its own independent QAudioSink instead of sharing the main window's single one.
void NDIMainWindow::InitializeAudio(int sampleRate, int numChannels,
                                     QAudioSink *&sink, QIODevice *&device)
{
    QAudioFormat format;
    format.setSampleRate(sampleRate);
    format.setChannelCount(numChannels);
    format.setSampleFormat(QAudioFormat::Float);

    QAudioDevice defaultOutputDevice = QMediaDevices::defaultAudioOutput();
    if (!defaultOutputDevice.isFormatSupported(format)) {
        qWarning() << "Raw audio format not supported by default device! sr=" << sampleRate << "ch=" << numChannels;
    }

    sink   = new QAudioSink(defaultOutputDevice, format, this);
    device = sink->start();
}

void NDIMainWindow::onFrameReadyCH1(const QImage &image)
{
    // PERF: image is already scaled to 640x360 by the worker thread.
    // Main thread only converts to QPixmap and sets it — minimal work.
    ui.labelCH1->setPixmap(QPixmap::fromImage(image));
}

void NDIMainWindow::onFrameReadyCH2(const QImage &image)
{
    ui.labelCH2->setPixmap(QPixmap::fromImage(image));
}

// GPT
QImage NDIMainWindow::convertUYVYToRGB32(const NDIlib_video_frame_v2_t &videoFrame)
{
    int width = videoFrame.xres;
    int height = videoFrame.yres;
    // Pointer to the UYVY data from NDI
    const uint8_t* uyvyData = videoFrame.p_data;
    // Create an empty QImage with the desired format
    QImage image(width, height, QImage::Format_RGB32);

    // Loop through each row
    for (int y = 0; y < height; y++)
    {
        // Get pointer to the start of the scanline
        uint32_t* dest = reinterpret_cast<uint32_t*>(image.scanLine(y));

        // Process two pixels per loop iteration
        for (int x = 0; x < width; x += 2)
        {
            // Read 4 bytes: U0, Y0, V0, Y1
            uint8_t U = *uyvyData++;
            uint8_t Y1 = *uyvyData++;
            uint8_t V = *uyvyData++;
            uint8_t Y2 = *uyvyData++;

            // Conversion constants (for YUV [16,235] range)
            int C1 = Y1 - 16;
            int D  = U - 128;
            int E  = V - 128;

            // First pixel conversion
            int R1 = (298 * C1 + 409 * E + 128) >> 8;
            int G1 = (298 * C1 - 100 * D - 208 * E + 128) >> 8;
            int B1 = (298 * C1 + 516 * D + 128) >> 8;
            // Clamp the values to [0, 255]
            R1 = (R1 < 0) ? 0 : (R1 > 255 ? 255 : R1);
            G1 = (G1 < 0) ? 0 : (G1 > 255 ? 255 : G1);
            B1 = (B1 < 0) ? 0 : (B1 > 255 ? 255 : B1);
            // Store the first pixel with an opaque alpha channel
            dest[x] = 0xff000000 | (R1 << 16) | (G1 << 8) | B1;

            // Second pixel conversion
            int C2 = Y2 - 16;
            int R2 = (298 * C2 + 409 * E + 128) >> 8;
            int G2 = (298 * C2 - 100 * D - 208 * E + 128) >> 8;
            int B2 = (298 * C2 + 516 * D + 128) >> 8;
            R2 = (R2 < 0) ? 0 : (R2 > 255 ? 255 : R2);
            G2 = (G2 < 0) ? 0 : (G2 > 255 ? 255 : G2);
            B2 = (B2 < 0) ? 0 : (B2 > 255 ? 255 : B2);
            dest[x + 1] = 0xff000000 | (R2 << 16) | (G2 << 8) | B2;
        }
    }

    return image;
}

QImage NDIMainWindow::convertBGRAToRGB32(const NDIlib_video_frame_v2_t &videoFrame)
{
    int width = videoFrame.xres;
    int height = videoFrame.yres;
    const uint8_t* bgraData = videoFrame.p_data;

    // Create a QImage with the target format (RGB32)
    QImage image(width, height, QImage::Format_RGB32);

    // Process each row of the image
    for (int y = 0; y < height; y++)
    {
        // Pointer to the source BGRA data for the current row
        const uint8_t* srcLine = bgraData + y * (width * 4);
        // Pointer to the destination row in QImage
        uint32_t* destLine = reinterpret_cast<uint32_t*>(image.scanLine(y));

        // Process each pixel in the current row
        for (int x = 0; x < width; x++)
        {
            // BGRA ordering: byte 0 = Blue, byte 1 = Green, byte 2 = Red, byte 3 = Alpha
            uint8_t B = srcLine[x * 4 + 0];
            uint8_t G = srcLine[x * 4 + 1];
            uint8_t R = srcLine[x * 4 + 2];
            // Optionally, you could use the provided alpha from srcLine[x*4+3],
            // but for RGB32 we usually enforce opaque pixels (alpha = 0xff)
            destLine[x] = (0xff << 24) | (R << 16) | (G << 8) | (B);
        }
    }

    return image;

}

// CoPilot
QImage NDIMainWindow::convertUYVYToRGB32CP(const NDIlib_video_frame_v2_t &videoFrame)
{
    QImage image(videoFrame.xres, videoFrame.yres, QImage::Format_RGB32);
    for (int y = 0; y < videoFrame.yres; ++y) {
        const uint8_t* src = videoFrame.p_data + y * videoFrame.line_stride_in_bytes;
        uint8_t* dst = image.scanLine(y);
        for (int x = 0; x < videoFrame.xres; x += 2) {
            uint8_t u = src[0];
            uint8_t y1 = src[1];
            uint8_t v = src[2];
            uint8_t y2 = src[3];

            int c = y1 - 16;
            int d = u - 128;
            int e = v - 128;

            int r = (298 * c + 409 * e + 128) >> 8;
            int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
            int b = (298 * c + 516 * d + 128) >> 8;

            dst[0] = qBound(0, r, 255);
            dst[1] = qBound(0, g, 255);
            dst[2] = qBound(0, b, 255);
            dst[3] = 255;

            c = y2 - 16;
            r = (298 * c + 409 * e + 128) >> 8;
            g = (298 * c - 100 * d - 208 * e + 128) >> 8;
            b = (298 * c + 516 * d + 128) >> 8;

            dst[4] = qBound(0, r, 255);
            dst[5] = qBound(0, g, 255);
            dst[6] = qBound(0, b, 255);
            dst[7] = 255;

            src += 4;
            dst += 8;
        }
    }
    return image;
}

void NDIMainWindow::PrintNDISources()
{
    if (!ndiSources || ndiSourceCount == 0) {
        printf("No NDI sources available to print.\n");
        return;
    }

    for (uint32_t i = 0; i < ndiSourceCount; ++i) {
        printf("Source %u:\n", i + 1);
        printf("  Name: %s\n", ndiSources[i].p_ndi_name ? ndiSources[i].p_ndi_name : "Unknown");
        printf("  URL: %s\n", ndiSources[i].p_url_address ? ndiSources[i].p_url_address : "Unknown");
    }
}

void NDIMainWindow::InitNDISources()
{
    // FIX: Create the finder only once; destroying it mid-session invalidates the
    // ndiSources pointer returned by NDIlib_find_get_current_sources().
    if (ndiFinder) return;

    NDIlib_find_create_t find_create;
    find_create.show_local_sources = false;
    find_create.p_groups = nullptr;

    ndiFinder = NDIlib_find_create_v2(&find_create);
    if (!ndiFinder) {
        QMessageBox::critical(this, "Error", "Failed to create NDI finder.");
        return;
    }
}

void NDIMainWindow::DiscoverNDISources()
{
    // FIX: Do NOT destroy/recreate the finder here — the finder owns the ndiSources
    // memory and destroying it causes a dangling pointer in active receivers.
    if (!ndiFinder) {
        InitNDISources();
        if (!ndiFinder) return;
    }

    // 1000 ms is enough per cycle; the timer already fires every 5 s.
    NDIlib_find_wait_for_sources(ndiFinder, 1000);

    // Get the current sources
    ndiSourceCount = 0;
    ndiSources = NDIlib_find_get_current_sources(ndiFinder, &ndiSourceCount);

    // Track active sources
    QSet<QString> activeSources;
    for (uint32_t i = 0; i < ndiSourceCount; ++i) {
        QString sourceIdentifier = GetSourceIdentifier(ndiSources[i]);
        activeSources.insert(sourceIdentifier);

        // Check if the source is already mapped
        if (sourceToChannelMap.contains(sourceIdentifier)) {
            // Source is already mapped, ensure it is connected
            QLabel *channelLabel = sourceToChannelMap[sourceIdentifier];
            if (channelLabel == ui.labelCH1 && !ndiReceiverCH1) {
                CreateNDIReceiver(i, ndiReceiverCH1, videoWorkerCH1, videoThreadCH1);
                ui.lblTxtCH1->setText(QString("CH1: %1").arg(sourceIdentifier)); // Update label text
            } else if (channelLabel == ui.labelCH2 && !ndiReceiverCH2) {
                CreateNDIReceiver(i, ndiReceiverCH2, videoWorkerCH2, videoThreadCH2);
                ui.lblTxtCH2->setText(QString("CH2: %1").arg(sourceIdentifier)); // Update label text
            }
        } else {
            // New source, map it to the next available channel
            if (!ndiReceiverCH1) {
                sourceToChannelMap[sourceIdentifier] = ui.labelCH1;
                CreateNDIReceiver(i, ndiReceiverCH1, videoWorkerCH1, videoThreadCH1);
                ui.lblTxtCH1->setText(QString("CH1: %1").arg(sourceIdentifier)); // Update label text
            } else if (!ndiReceiverCH2) {
                sourceToChannelMap[sourceIdentifier] = ui.labelCH2;
                CreateNDIReceiver(i, ndiReceiverCH2, videoWorkerCH2, videoThreadCH2);
                ui.lblTxtCH2->setText(QString("CH2: %1").arg(sourceIdentifier)); // Update label text
            } else {
                qDebug() << "No available channels for source:" << sourceIdentifier;
            }
        }
    }

    // Handle lost sources (sources that are no longer active and not connected)
    for (auto it = sourceToChannelMap.begin(); it != sourceToChannelMap.end(); ) {
        QString sourceIdentifier = it.key();

        // Check if the source is not in active sources and is not connected
        bool isConnected = (it.value() == ui.labelCH1 && ndiReceiverCH1) || 
                           (it.value() == ui.labelCH2 && ndiReceiverCH2);

        if (!activeSources.contains(sourceIdentifier) && !isConnected) {
            qDebug() << "Source lost:" << sourceIdentifier;
            if (it.value() == ui.labelCH1) {
                ui.lblTxtCH1->setText("CH1: No Source"); // Reset label text
            } else if (it.value() == ui.labelCH2) {
                ui.lblTxtCH2->setText("CH2: No Source"); // Reset label text
            }
            it = sourceToChannelMap.erase(it); // Remove the lost source from the map
        } else {
            ++it;
        }
    }
}

QString NDIMainWindow::GetSourceIdentifier(const NDIlib_source_t &source)
{
    // Combine the source IP and port to create a unique identifier
    QString identifier = QString("%1:%2")
                             .arg(source.p_url_address ? source.p_url_address : "Unknown")
                             .arg(source.p_ndi_name ? source.p_ndi_name : "Unknown");
    return identifier;
}

void NDIMainWindow::CreateNDIReceiver(int index, NDIlib_recv_instance_t &receiver, VideoFrameWorker *&worker, QThread *&thread)
{
    if (index >= ndiSourceCount) {
        qWarning() << "Invalid source index:" << index;
        return;
    }

    // PERF: Request BGRA output so the NDI SDK converts UYVY→BGRA internally using
    // its SIMD path instead of our scalar loop. This is the fastest color format for
    // direct QImage wrapping. allow_video_fields=false requests progressive frames
    // (simpler, lower latency) and highest bandwidth gives best quality over WiFi.
    NDIlib_recv_create_v3_t recvDesc;
    recvDesc.color_format       = NDIlib_recv_color_format_BGRX_BGRA;
    recvDesc.bandwidth          = NDIlib_recv_bandwidth_highest;
    recvDesc.allow_video_fields = false;
    recvDesc.p_ndi_recv_name    = nullptr;

    receiver = NDIlib_recv_create_v3(&recvDesc);
    if (!receiver) {
        QMessageBox::critical(this, "Error", "Failed to create NDI receiver.");
        return;
    }

    // FIX: Copy the source struct locally so the receiver connection stays valid
    // even after the next DiscoverNDISources() call refreshes the ndiSources pointer.
    NDIlib_source_t sourceCopy = ndiSources[index];
    NDIlib_recv_connect(receiver, &sourceCopy);

    // Create and start the worker thread
    worker = new VideoFrameWorker(this, receiver); // Pass the specific receiver
    thread = new QThread(this);
    worker->moveToThread(thread);

    QString sourceIdentifier = GetSourceIdentifier(ndiSources[index]);
    QLabel *channelLabel = sourceToChannelMap.value(sourceIdentifier, nullptr);

    if (channelLabel == ui.labelCH1) {
        connect(worker, &VideoFrameWorker::frameReady, this, &NDIMainWindow::onFrameReadyCH1);
        ui.lblTxtCH1->setText(QString("CH1: %1").arg(sourceIdentifier)); // Update label text
    } else if (channelLabel == ui.labelCH2) {
        connect(worker, &VideoFrameWorker::frameReady, this, &NDIMainWindow::onFrameReadyCH2);
        ui.lblTxtCH2->setText(QString("CH2: %1").arg(sourceIdentifier)); // Update label text
    }

    connect(thread, &QThread::started, worker, &VideoFrameWorker::process);
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);

    thread->start();

    qDebug() << "Receiver created for index:" << index;
    qDebug() << "Worker initialized:" << worker;
    qDebug() << "Thread initialized:" << thread;
}

void NDIMainWindow::GetNDISourceByName()
{
    // Create NDI receiver for a specific source by name
    NDIlib_recv_create_v3_t ndiRecvCreateDesc;
    ndiRecvCreateDesc.source_to_connect_to.p_ndi_name = "CH1"; // Replace "CH1" with the desired source name
    ndiRecvCreateDesc.source_to_connect_to.p_url_address = nullptr; // Optional: Set to nullptr if not needed

    ndiReceiverCH1 = NDIlib_recv_create_v3(&ndiRecvCreateDesc);
    if (!ndiReceiverCH1) {
        QMessageBox::critical(this, "Error", "Failed to create NDI receiver for the specified source.");
        return;
    }

    qDebug() << "NDI receiver created for source: CH1";
}

