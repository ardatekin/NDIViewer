#include "sourcediscoveryworker.h"
#include "ndimainwindow.h"

SourceDiscoveryWorker::SourceDiscoveryWorker(NDIMainWindow *mainWindow, QObject *parent)
    : QObject(parent), mainWindow(mainWindow)
{
    discoveryTimer = new QTimer(this);
    connect(discoveryTimer, &QTimer::timeout, this, [this]() {
        // FIX: Marshal back to the main thread so DiscoverNDISources() can safely touch
        // UI elements and NDI state (direct connection would run it in discoveryThread).
        NDIMainWindow *mw = this->mainWindow;
        QMetaObject::invokeMethod(mw, [mw]() {
            mw->DiscoverNDISources();
        }, Qt::QueuedConnection);
    });
}

void SourceDiscoveryWorker::startDiscovery()
{
    discoveryTimer->start(5000); // Call DiscoverNDISources every 5 seconds
}

void SourceDiscoveryWorker::stopDiscovery()
{
    discoveryTimer->stop();
}
