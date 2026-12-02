#include <QtTest>

#include "keycodes.h"

using namespace fixer;

namespace {

KeyboardLayout layoutOf(const QString &layouts, const QString &variant = {}, const QString &options = {}) {
    KeyboardLayout layout;
    layout.layout = layouts;
    layout.variant = variant;
    layout.options = options;
    return layout;
}

} // namespace

class KeycodesTests : public QObject {
    Q_OBJECT

private slots:
    void usRuFindsCAndVInTheFirstLayout() {
        const LatinKeycodes codes = resolveLatinKeycodes(layoutOf("us,ru", ","));
        QVERIFY(codes.resolved);
        QCOMPARE(codes.c, 54);
        QCOMPARE(codes.v, 55);
        QVERIFY(!codes.layoutName.isEmpty());
    }

    void ruUsFindsCAndVInTheSecondLayout() {
        // The Russian layout has no Latin c at level 0, so the keys come from
        // the second layout, and the name says so.
        const LatinKeycodes usFirst = resolveLatinKeycodes(layoutOf("us,ru", ","));
        const LatinKeycodes codes = resolveLatinKeycodes(layoutOf("ru,us", ","));
        QVERIFY(codes.resolved);
        QCOMPARE(codes.c, 54);
        QCOMPARE(codes.v, 55);
        QCOMPARE(codes.layoutName, usFirst.layoutName);
    }

    void dvorakMovesCAndV() {
        const LatinKeycodes codes = resolveLatinKeycodes(layoutOf("us", "dvorak"));
        QVERIFY(codes.resolved);
        QCOMPARE(codes.c, 31);
        QCOMPARE(codes.v, 60);
    }

    void unknownOptionsDoNotLoseTheLayout() {
        const LatinKeycodes codes = resolveLatinKeycodes(layoutOf("us", "dvorak", "fixer-no-such:option"));
        QVERIFY(codes.resolved);
        QCOMPARE(codes.c, 31);
        QCOMPARE(codes.v, 60);
    }

    void nonsenseLayoutGivesTheDefaults() {
        const LatinKeycodes codes = resolveLatinKeycodes(layoutOf("fixer-no-such-layout"));
        QVERIFY(!codes.resolved);
        QCOMPARE(codes.c, 54);
        QCOMPARE(codes.v, 55);
        QVERIFY(codes.layoutName.isEmpty());
    }

    void layoutWithoutLatinLettersGivesTheDefaults() {
        const LatinKeycodes codes = resolveLatinKeycodes(layoutOf("ru"));
        QVERIFY(!codes.resolved);
        QCOMPARE(codes.c, 54);
        QCOMPARE(codes.v, 55);
    }

    void isValidKeySpecAcceptsACode() {
        QVERIFY(isValidKeySpec("code:54"));
        QVERIFY(isValidKeySpec("code:1"));
        QVERIFY(isValidKeySpec("code:9999"));
    }

    void isValidKeySpecRefusesEverythingElse() {
        QVERIFY(!isValidKeySpec("C"));
        QVERIFY(!isValidKeySpec("auto"));
        QVERIFY(!isValidKeySpec("code:"));
        QVERIFY(!isValidKeySpec("code:99999"));
        QVERIFY(!isValidKeySpec("code:-5"));
        QVERIFY(!isValidKeySpec("Code:54"));
        QVERIFY(!isValidKeySpec(" code:54"));
        QVERIFY(!isValidKeySpec("code:54\n"));
        QVERIFY(!isValidKeySpec("code:54\""));
        QVERIFY(!isValidKeySpec("code:5\"4"));
        QVERIFY(!isValidKeySpec("code:54' })"));
        QVERIFY(!isValidKeySpec(""));
    }
};

QTEST_GUILESS_MAIN(KeycodesTests)
#include "keycodes_tests.moc"
