# 更新判定的纯逻辑：清单校验与线路规则。只依赖 QtCore，不带网络与界面，
# 可被测试和主程序共用。ui.pri 与 update.pri 都会引入本文件，用 QQCOM_PRI 防止重复加入。
!contains(QQCOM_PRI, updatecore) {
    QQCOM_PRI += updatecore
    INCLUDEPATH += $$PWD $$PWD/.. $$PWD/../..

    SOURCES += \
        $$PWD/updatemanifest.cpp \
        $$PWD/updateroute.cpp

    HEADERS += \
        $$PWD/updatemanifest.h \
        $$PWD/updateroute.h
}
