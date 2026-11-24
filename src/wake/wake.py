# Listens for Wexxy's wake phrases, entirely on this machine.
#
# Reads 16 kHz mono signed 16-bit audio on stdin and prints WAKE on stdout
# each time one of the phrases is heard. The recognizer's vocabulary is
# limited to the phrases themselves, so nothing else that is said is ever
# turned into text, kept, or sent anywhere.
#
# usage: wake.py MODEL_DIR PHRASE [PHRASE...]
import json
import sys

import vosk

vosk.SetLogLevel(-1)
model = vosk.Model(sys.argv[1])
phrases = [" ".join(phrase.lower().split()) for phrase in sys.argv[2:]]

missing = sorted({word for phrase in phrases for word in phrase.split() if model.vosk_model_find_word(word) < 0})
if missing:
    print("ERROR " + " ".join(missing), flush=True)
    sys.exit(2)

recognizer = vosk.KaldiRecognizer(model, 16000, json.dumps(phrases + ["[unk]"]))
print("READY", flush=True)

while True:
    audio = sys.stdin.buffer.read(3200)  # a tenth of a second
    if not audio:
        break
    if recognizer.AcceptWaveform(audio):
        heard = json.loads(recognizer.Result()).get("text", "")
    else:
        # Partial results arrive while the phrase is still being finished, so
        # recording can start before the question that follows it.
        heard = json.loads(recognizer.PartialResult()).get("partial", "")
    if any(phrase in heard for phrase in phrases):
        print("WAKE", flush=True)
        recognizer.Reset()
