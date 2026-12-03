// SPDX-License-Identifier: GPL-3.0-or-later
// Names of received files, which come from other devices and so can't be trusted.
#include "filenames.h"

#include <QTest>

using namespace Qt::Literals::StringLiterals;

class FileNamesTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void safe_data()
    {
        QTest::addColumn<QString>("raw");
        QTest::addColumn<QString>("unixName");
        QTest::addColumn<QString>("windowsName");

        QTest::newRow("plain") << u"photo.jpg"_s << u"photo.jpg"_s << u"photo.jpg"_s;
        QTest::newRow("spaces kept") << u"My Report (final).pdf"_s << u"My Report (final).pdf"_s << u"My Report (final).pdf"_s;
        QTest::newRow("unix path") << u"../../.bashrc"_s << u"bashrc"_s << u"bashrc"_s;
        QTest::newRow("absolute") << u"/etc/passwd"_s << u"passwd"_s << u"passwd"_s;
        QTest::newRow("windows path") << u"..\\..\\AppData\\evil.exe"_s << u"\\..\\AppData\\evil.exe"_s << u"evil.exe"_s;
        QTest::newRow("drive") << u"C:evil.exe"_s << u"C:evil.exe"_s << u"C_evil.exe"_s;
        QTest::newRow("stream") << u"a.txt:hidden"_s << u"a.txt:hidden"_s << u"a.txt_hidden"_s;
        QTest::newRow("reserved chars") << u"a<b>|c?*\"d"_s << u"a<b>|c?*\"d"_s << u"a_b__c___d"_s;
        QTest::newRow("control") << u"a\tb\nc"_s << u"a\tb\nc"_s << u"a_b_c"_s;
        QTest::newRow("nul") << QString(u"a"_s + QChar(0) + u"b"_s) << u"ab"_s << u"ab"_s;
        QTest::newRow("hidden") << u"...hidden"_s << u"hidden"_s << u"hidden"_s;
        QTest::newRow("trailing dots") << u"name. . "_s << u"name. ."_s << u"name"_s;
        QTest::newRow("device") << u"CON"_s << u"CON"_s << u"_CON"_s;
        QTest::newRow("device ext") << u"nul.txt"_s << u"nul.txt"_s << u"_nul.txt"_s;
        QTest::newRow("device com") << u"COM1.log"_s << u"COM1.log"_s << u"_COM1.log"_s;
        QTest::newRow("not device") << u"console.txt"_s << u"console.txt"_s << u"console.txt"_s;
        QTest::newRow("nothing left") << u"/"_s << u""_s << u""_s;
        QTest::newRow("dots only") << u"..."_s << u""_s << u""_s;
        QTest::newRow("unicode") << u"Käyttöohje – ÅÄÖ.pdf"_s << u"Käyttöohje – ÅÄÖ.pdf"_s << u"Käyttöohje – ÅÄÖ.pdf"_s;
    }

    void safe()
    {
        QFETCH(QString, raw);
        QFETCH(QString, unixName);
        QFETCH(QString, windowsName);
        QCOMPARE(FileNames::safe(raw, false), unixName);
        QCOMPARE(FileNames::safe(raw, true), windowsName);
    }
};

QTEST_GUILESS_MAIN(FileNamesTest)
#include "filenamestest.moc"
