# OTA 客户端：读取静态清单、下载 Release zip，并交给独立 updater 覆盖安装。
# 清单与线路判定在 updatecore.pri，这里只放依赖网络与界面的服务。
QT += network widgets
INCLUDEPATH += $$PWD $$PWD/.. $$PWD/../..

include($$PWD/updatecore.pri)

SOURCES += \
    $$PWD/packagedownload.cpp \
    $$PWD/updateservice.cpp

HEADERS += \
    $$PWD/packagedownload.h \
    $$PWD/updateservice.h
