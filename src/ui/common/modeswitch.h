#ifndef MODESWITCH_H
#define MODESWITCH_H

#include <QAbstractButton>
#include <QString>

// 两档开关：一条轨道上并排两个词，主色滑块压在当前那一档上，点一下换到另一档。
// 勾选 = 右边那一档。轨道、滑块和文字都由控件自己画：轨道不透明、滑块取当前主色，
// 换明暗、换主色、铺背景图之后，哪一档在用仍然一眼看得出来。字号由样式表的 ModeSwitch 规则给。
class ModeSwitch : public QAbstractButton
{
    Q_OBJECT
public:
    ModeSwitch(const QString &leftText, const QString &rightText, QWidget *parent = nullptr);

    QString leftText() const { return m_left; }
    QString rightText() const { return m_right; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QString m_left;
    QString m_right;
};

#endif
