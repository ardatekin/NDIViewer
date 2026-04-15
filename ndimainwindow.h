#pragma once

#include <QMainWindow>
#include <QWidget>
#include "ui_ndimainwindow.h"
#include <QLabel>
#include <QTimer>
#include <QAudioSink>
#include <QMediaDevices>
#include <QAudioFormat>
#include <Processing.NDI.Lib.h>
#include <QThread>
#include <atomic>
#include "sourcediscoveryworker.h"
#include <QMap>
#include <QString>

// Forward declaration of NDIMainWindow
class NDIMainWindow;

class VideoFrameWorker : public QObject
{
    Q_OBJECT

public:
    explicit VideoFrameWorker(NDIMainWindow *mainWindow, NDIlib_recv_instance_t &receiver);

    void stopProcessing(); // Function to stop the worker thread

    // Each worker owns its own audio sink to keep CH1/CH2 audio independent
    QAudioSink *audioSink   = nullptr;
    QIODevice  *audioDevice = nullptr;

public slots:
    void process();

signals:
    void frameReady(const QImage &image); // Signal to send the processed frame to the main thread

private:
    NDIMainWindow *mainWindow;
    NDIlib_recv_instance_t &receiver; // Reference to the specific receiver
    std::atomic<bool> keepRunning{true}; // Flag to control the processing loop
};

class NDIMainWindow : public QMainWindow
{
    Q_OBJECT

public:
    NDIMainWindow(QWidget *parent = nullptr);
    ~NDIMainWindow();

    void GetNDISourceByName();
    void DiscoverNDISources();

private slots:
    void onBtnCloseClicked();
    void onBtnReceiveClicked();
    void onFrameReadyCH1(const QImage &image); // Slot to handle the frame update for labelCH1
    void onFrameReadyCH2(const QImage &image); // Slot to handle the frame update for labelCH2

private:
    void InitNDISources();
    void CreateNDIReceiver(int index, NDIlib_recv_instance_t &receiver, VideoFrameWorker *&worker, QThread *&thread);
    // sampleRate/numChannels passed explicitly so the audioFrame struct is not accessed cross-thread
    void InitializeAudio(int sampleRate, int numChannels, QAudioSink *&sink, QIODevice *&device);
    QImage convertUYVYToRGB32CP(const NDIlib_video_frame_v2_t &videoFrame);
    QImage convertUYVYToRGB32(const NDIlib_video_frame_v2_t &videoFrame);
    QImage convertBGRAToRGB32(const NDIlib_video_frame_v2_t &videoFrame);
    void PrintNDISources();
    QString GetSourceIdentifier(const NDIlib_source_t &source); // Helper to get source identifier

    // New members for source discovery worker
    QThread *discoveryThread;
    SourceDiscoveryWorker *discoveryWorker;

    // New members for source-to-channel mapping
    QMap<QString, QLabel*> sourceToChannelMap;

    friend class VideoFrameWorker;

private:
    Ui::NDIMainWindow ui;
    NDIlib_recv_instance_t ndiReceiverCH1;
    NDIlib_recv_instance_t ndiReceiverCH2; // Second receiver
    NDIlib_find_instance_t ndiFinder;
    const NDIlib_source_t* ndiSources;
    uint32_t ndiSourceCount;

    QThread *videoThreadCH1;
    VideoFrameWorker *videoWorkerCH1;

    QThread *videoThreadCH2; // Second thread
    VideoFrameWorker *videoWorkerCH2; // Second worker
};