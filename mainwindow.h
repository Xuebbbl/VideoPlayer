// mainwindow.h
#pragma once

#include <QMainWindow>
#include <QString>

QT_BEGIN_NAMESPACE
namespace Ui { class MainWindow; }
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow();

private slots:
    void on_pushButtonOpen_clicked();   // “浏览...” 按钮
    void on_pushButtonPlay_clicked();   // “播放” 按钮
    void on_pushButtonStop_clicked();   // “停止” 按钮

private:
    Ui::MainWindow *ui;
    QString m_filePath;                 // 当前选择的视频文件路径
};
