#include "sp/input/HidKeyboard.h"

#include <QtTest>

using sp::HidKeyboard;

namespace {

QByteArray hex(const char* text)
{
    return QByteArray::fromHex(QByteArray(text).replace(' ', ""));
}

} // namespace

class HidKeyboardTest : public QObject {
    Q_OBJECT

private slots:
    void descriptor_is_a_boot_keyboard()
    {
        const QByteArray d = HidKeyboard::reportDescriptor();
        QVERIFY(d.startsWith(hex("05 01 09 06 a1 01")));   // Generic Desktop / Keyboard / Application
        QVERIFY(d.endsWith(hex("75 08 95 06 81 00 c0")));  // six 8-bit key slots
        QVERIFY(d.contains(hex("29 65")));                 // usage maximum = kMaxUsage
        QCOMPARE(d.size(), 63);
    }

    void idle_report_is_eight_zero_bytes()
    {
        QCOMPARE(HidKeyboard().report(), QByteArray(8, '\0'));
    }

    void keys_and_modifiers()
    {
        HidKeyboard k;
        QVERIFY(k.set(0xE1, true));    // left Shift
        QCOMPARE(k.report(), hex("02 00 00 00 00 00 00 00"));
        QVERIFY(k.set(0x04, true));    // A
        QCOMPARE(k.report(), hex("02 00 04 00 00 00 00 00"));
        QVERIFY(k.set(0xE6, true));    // right Alt
        QVERIFY(k.set(0x1D, true));    // Z
        QCOMPARE(k.report(), hex("42 00 04 1d 00 00 00 00"));
        QVERIFY(k.set(0x04, false));
        QVERIFY(k.set(0xE1, false));
        QCOMPARE(k.report(), hex("40 00 1d 00 00 00 00 00"));
    }

    void unchanged_state_reports_no_change()
    {
        HidKeyboard k;
        QVERIFY(k.set(0x04, true));
        QVERIFY(!k.set(0x04, true));    // a repeat
        QVERIFY(!k.set(0x05, false));   // released without a press
        QVERIFY(!k.set(0xE0, false));
        QVERIFY(k.set(0xE0, true));
        QVERIFY(!k.set(0xE0, true));
    }

    void unsupported_usages_are_refused()
    {
        HidKeyboard k;
        for (int usage : {0x00, 0x01, 0x03, 0x66, 0x87, 0xDF, 0xE8, 0xFF}) {
            QVERIFY2(!HidKeyboard::isSupported(quint8(usage)), qPrintable(QString::number(usage, 16)));
            QVERIFY(!k.set(quint8(usage), true));
        }
        QVERIFY(HidKeyboard::isSupported(0x04));
        QVERIFY(HidKeyboard::isSupported(0x65));
        QVERIFY(HidKeyboard::isSupported(0xE0));
        QVERIFY(HidKeyboard::isSupported(0xE7));
        QCOMPARE(k.report(), QByteArray(8, '\0'));
    }

    void seventh_key_is_roll_over_and_recovers()
    {
        HidKeyboard k;
        for (quint8 usage = 0x04; usage < 0x0A; ++usage)
            QVERIFY(k.set(usage, true));
        QCOMPARE(k.report(), hex("00 00 04 05 06 07 08 09"));
        QVERIFY(k.set(0x0A, true));
        QVERIFY(k.set(0xE0, true));
        QCOMPARE(k.report(), hex("01 00 01 01 01 01 01 01"));   // modifiers stay valid
        QVERIFY(k.set(0x04, false));
        QCOMPARE(k.report(), hex("01 00 05 06 07 08 09 0a"));
    }

    void release_all()
    {
        HidKeyboard k;
        QVERIFY(!k.releaseAll());
        k.set(0xE0, true);
        k.set(0x10, true);
        QVERIFY(k.releaseAll());
        QCOMPARE(k.report(), QByteArray(8, '\0'));
        QVERIFY(!k.releaseAll());
    }
};

QTEST_APPLESS_MAIN(HidKeyboardTest)
#include "hid_keyboard_test.moc"
