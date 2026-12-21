/*
 * SPDX-FileCopyrightText: 2000-2005 Pham Kim Long <unikey@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.0-or-later
 */

#ifndef __UKENGINE_H
#define __UKENGINE_H

#include "charset.h"
#include "inputproc.h"
#include "mactab.h"
#include "vnlexi.h"
#include <cstdint>

// This is a shared object among processes, do not put any pointer in it
struct UkSharedMem {
    // states
    bool vietKey;

    UnikeyOptions options;
    UkInputProcessor input;
    bool usrKeyMapLoaded;
    int usrKeyMap[256];
    int charsetId;

    CMacroTable macStore;
};

#define MAX_UK_ENGINE 128

enum VnWordForm { vnw_nonVn, vnw_empty, vnw_c, vnw_v, vnw_cv, vnw_vc, vnw_cvc };

struct KeyBufEntry {
    unsigned int keyCode;
    unsigned char chType;
    bool converted;
};

class UkEngine {
public:
    UkEngine();
    void setCtrlInfo(UkSharedMem *p) { m_pCtrl = p; }

    void setCapsState(int shiftPressed, int capsLockOn) {
        m_shiftPressed = shiftPressed;
        m_capsLockOn = capsLockOn;
    }

    bool atWordBeginning() const;

    int process(unsigned int keyCode, int &backs, unsigned char *outBuf,
                int &outSize, UkOutputType &outType);
    // just pass through without filtering
    void pass(int keyCode);
    // append a raw character without applying input method key mappings
    void passSymbol(int keyCode);
    // rebuild preedit from surrounding char
    void rebuildChar(VnLexiName ch, int &backs, unsigned char *outBuf,
                     int &outSize);

    void setSingleMode();

    int processBackspace(int &backs, unsigned char *outBuf, int &outSize,
                         UkOutputType &outType);
    void reset();
    int restoreKeyStrokes(int &backs, unsigned char *outBuf, int &outSize,
                          UkOutputType &outType);

    // following methods must be public just to enable the use of pointers to
    // them they should not be called from outside.
    int processTone(UkKeyEvent &ev);
    int processRoof(UkKeyEvent &ev);
    int processHook(UkKeyEvent &ev);
    int processAppend(UkKeyEvent &ev);
    int appendVowel(UkKeyEvent &ev);
    int appendConsonnant(UkKeyEvent &ev);
    int processDd(UkKeyEvent &ev);
    int processMapChar(UkKeyEvent &ev);
    int processTelexW(UkKeyEvent &ev);
    int processEscChar(UkKeyEvent &ev);

protected:
    static bool m_classInit;
    int m_shiftPressed;
    int m_capsLockOn;
    UkSharedMem *m_pCtrl;
    UkKeyEvent m_ev;

    int m_changePos;
    int m_backs;
    int m_bufSize;
    int m_current;
    int m_singleMode;

    int m_keyBufSize;
    // unsigned int m_keyStrokes[MAX_UK_ENGINE];
    KeyBufEntry m_keyStrokes[MAX_UK_ENGINE];
    int m_keyCurrent;
    bool m_toEscape;

    // variables valid in one session
    unsigned char *m_pOutBuf;
    int *m_pOutSize;
    bool m_outputWritten;
    bool m_reverted;
    bool m_keyRestored;
    bool m_keyRestoring;
    UkOutputType m_outType;
    mutable VnCharset *m_pCharset;
    mutable int m_charsetId;

    struct WordInfo {
        // info for word ending at this position
        VnWordForm form;
        // canonical symbol, after caps, tone are removed
        // for non-Vn, vnSym == -1
        VnLexiName vnSym;
        int keyCode;

        union {
            VowelSeq vseq;
            ConSeq cseq;
        };

        // info for current symbol
        std::uint8_t caps;
        std::int8_t  tone;
        std::int8_t  c1Offset, vOffset, c2Offset;
    };

    WordInfo m_buffer[MAX_UK_ENGINE];

    int processHookWithUO(UkKeyEvent &ev);
    int macroMatch(UkKeyEvent &ev);
    void markChange(int pos);
    inline void prepareBuffer() { // make sure we have at least 10 entries available
        if (m_current >= 0 && m_current + 10 >= m_bufSize)
            prepareBufferSlow();
        if (m_keyCurrent > 0 && m_keyCurrent + 1 >= m_keyBufSize)
            prepareKeyBufferSlow();
    }
    void prepareBufferSlow();
    void prepareKeyBufferSlow();
    int writeOutput(unsigned char *outBuf, int &outSize);
    int writeOutputSlow(unsigned char *outBuf, int &outSize);
    VnCharset *getOutputCharset() const;
    // int getSeqLength(int first, int last);
    int getSeqSteps(int first, int last) const;
    int getTonePosition(VowelSeq vs, bool terminated) const;
    void resetKeyBuf();
    int checkEscapeVIQR(UkKeyEvent &ev);
    int processNoSpellCheck(UkKeyEvent &ev);
    int processWordEnd(UkKeyEvent &ev);
    void synchKeyStrokeBuffer();
    bool lastWordHasVnMark() const;
    bool lastWordIsNonVn() const;
};

void SetupUnikeyEngine();

#endif
