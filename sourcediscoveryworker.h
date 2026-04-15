#pragma once

#include <QObject>
#include <QTimer>

class NDIMainWindow;

class SourceDiscoveryWorker : public QObject
{
    Q_OBJECT

public:
    explicit SourceDiscoveryWorker(NDIMainWindow *mainWindow, QObject *parent = nullptr);

public slots:
    void startDiscovery(); // Slot to start periodic discovery
    void stopDiscovery();  // Slot to stop periodic discovery

private:
    NDIMainWindow *mainWindow;
    QTimer *discoveryTimer;
};
