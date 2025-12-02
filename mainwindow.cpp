// mainwindow.cpp
#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <QFileDialog>
#include <QDebug>
#include <thread>

#include "player_sdl_ffmpeg.h"   // 播放逻辑

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    ui->setupUi(this);

    // 1. 让 frameVideo 拥有原生窗口句柄（Windows 下就是 HWND）
    ui->frameVideo->setAttribute(Qt::WA_NativeWindow);
    ui->frameVideo->setAttribute(Qt::WA_DontCreateNativeAncestors);

    WId wid = ui->frameVideo->winId();
    qDebug() << "frameVideo winId =" << wid;

    // 2. 把这个句柄交给 SDL 播放模块（转成 void*）
    set_sdl_native_window_handle(reinterpret_cast<void*>(wid));

    ui->pushButtonPlay->setEnabled(false);
}

MainWindow::~MainWindow()
{
    // 通知播放线程退出
    request_stop_playback();
    delete ui;
}

// “浏览...” 按钮
void MainWindow::on_pushButtonOpen_clicked()
{
    QString file = QFileDialog::getOpenFileName(
        this,
        tr("选择视频文件"),
        QString(),
        tr("视频文件 (*.mp4 *.avi *.mkv *.mov);;所有文件 (*.*)")
        );
    if (file.isEmpty())
        return;

    m_filePath = file;
    ui->lineEditFile->setText(file);
    ui->labelStatus->setText(tr("已选择：%1").arg(file));

    ui->pushButtonPlay->setEnabled(true);
}

// “播放” 按钮
void MainWindow::on_pushButtonPlay_clicked()
{
    if (m_filePath.isEmpty()) {
        ui->labelStatus->setText(tr("请先选择视频文件"));
        return;
    }

    ui->labelStatus->setText(tr("播放中..."));

    // ⚠ 播放函数是阻塞的，所以开个线程来跑，避免卡 UI
    QString path = m_filePath;
    std::thread([path]() {
        play_video_with_sdl_ffmpeg(path.toUtf8().constData());
    }).detach();
}

// “停止” 按钮
void MainWindow::on_pushButtonStop_clicked()
{
    request_stop_playback();
    ui->labelStatus->setText(tr("已停止"));
}
