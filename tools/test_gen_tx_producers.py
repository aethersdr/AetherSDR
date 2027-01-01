from pathlib import PureWindowsPath
import unittest
from unittest import mock

from gen_tx_producers import CONTROLLER, COORDINATOR, RADIO, make_manifest
from tx_review_source import cpp_source


def generate(files):
    sources = {
        COORDINATOR: """class TxCoordinator {
        public:
            enum class Activity : unsigned { Mox = 1, Atu = 2, Tune = 4, VoiceKeyer = 8 };
            Producer registerProducer();
        };""",
        CONTROLLER: """class TxController {
        public:
            class Input {
            public:
                bool valid() const;
                bool start() const;
                void stop() const;
                bool send(const QString& text) const;
                bool sendChar(const QString& text) const;
                bool bypassAtu() const;
            };
            static Input fromGrantedPtt(RadioModel* radio, const TxCoordinator::Request& request);
            Input capture(Activity activity);
            Input captureProgram(Activity activity);
            Input current(Activity activity) const;
        };""",
        RADIO: """class RadioModel : public QObject {
        public:
            TxCoordinator::Producer registerTxProducer(QObject* owner);
            bool requestProducerPttOn(const TxCoordinator::Request& input);
            void bindBridge(QObject* endpoint, std::function<void(const TxCoordinator::Context&)> publish);
            void submitAudio(const TxCoordinator::Context& context);
            void requestProducerPttOff(const TxCoordinator::Request& input);
            void newReviewableAction(std::function<void()> continuation,
                                     const TxCoordinator::Producer& input = {});
        private:
            void internalBookkeeping(const TxCoordinator::Request& input);
        };""",
        **files,
    }
    codes = {path: cpp_source(text)[0] for path, text in sources.items()}
    return make_manifest(codes, codes.__getitem__)


class TxProducerTest(unittest.TestCase):
    def test_derives_public_producer_verbs_and_activities(self):
        manifest = generate({"src/example.cpp": "model.newReviewableAction(callback, producer);"})
        self.assertIn("newReviewableAction", manifest["producer_api"])
        self.assertNotIn("internalBookkeeping", manifest["producer_api"])
        self.assertIn("VoiceKeyer", manifest["activity_enum"])
        self.assertEqual(manifest["producers"][0]["calls"], ["newReviewableAction"])

    def test_bridge_receiving_context_is_reviewable(self):
        manifest = generate({"src/bridge.cpp": "model.bindBridge(endpoint, publish);"})
        self.assertEqual(manifest["producers"][0]["calls"], ["bindBridge"])
        self.assertNotIn("submitAudio", manifest["producer_api"])

    def test_voice_keyer_route_and_tuner_activity_change(self):
        voice = "src/core/VoiceKeyerTxRoute.cpp"
        tuner = "src/gui/AtuPreTuneDialog.cpp"
        manifest = generate({
            voice: """auto producer = model.registerTxProducer(this);
                     model.requestProducerPttOn(input); model.requestProducerPttOff(input);""",
            tuner: "controller.captureProgram(external ? TxController::Activity::Tune : TxController::Activity::Atu);",
        })
        rows = {row["path"]: row for row in manifest["producers"]}
        self.assertEqual(rows[voice]["creates"], ["registerTxProducer"])
        self.assertEqual(rows[voice]["calls"], ["requestProducerPttOff", "requestProducerPttOn"])
        self.assertEqual(rows[tuner]["activities"], ["Atu", "Tune"])

    def test_producer_capture_and_controller_actions_use_declared_receivers(self):
        rows = generate({
            "src/example.h": "TxCoordinator::Producer m_owner; TxController::Input m_input;",
            "src/example.cpp": "const auto input = m_owner.request(); m_input.start(); guard.request();",
        })["producers"]
        self.assertEqual(rows, [{"path": "src/example.cpp", "creates": ["TxCoordinator::Producer::request"],
                                 "calls": ["TxController::Input::start"], "activities": []}])

    def test_header_declarations_are_found_with_windows_paths(self):
        with mock.patch("gen_tx_producers.Path", PureWindowsPath):
            self.test_producer_capture_and_controller_actions_use_declared_receivers()

    def test_verbs_chained_onto_an_input_factory_are_recorded(self):
        for call, verb in (("controller->capture(TxController::Activity::Mox).start()", "start"),
                           ("controller->capture(pick(a, b))\n    .send(text)", "send"),
                           ("controller->capture(activity).sendChar(text)", "sendChar"),
                           ("controller->capture(activity).bypassAtu()", "bypassAtu"),
                           ("TxController::fromGrantedPtt(m_radio, admission.input).start()", "start"),
                           ("controller->current(TxController::Activity::Mox).stop()", "stop")):
            with self.subTest(call=call):
                row, = generate({"src/example.cpp": f"TxController* controller; {call};"})["producers"]
                self.assertEqual(row["calls"], [f"TxController::Input::{verb}"])

    def test_local_transmit_activity_is_recorded(self):
        row, = generate({"src/example.cpp": "void RadioModel::beginLocalTxActivity(TxActivity activity) {}\n"
                                            "beginLocalTxActivity(TxActivity::VoiceKeyer);"})["producers"]
        self.assertEqual((row["calls"], row["activities"]), (["beginLocalTxActivity"], ["VoiceKeyer"]))

    def test_transmission_intent_from_vox_is_recorded(self):
        row, = generate({"src/example.cpp": "model.transmitModel().requestVoxEnable(on);"})["producers"]
        self.assertEqual(row["calls"], ["requestVoxEnable"])

    def test_model_member_pointers_keep_indirect_calls_in_the_manifest(self):
        row, = generate({"src/example.cpp": '''
            suspend(on, &TransmitModel::setVoxEnable, &Saved::vox);
            restore(saved.vox, &AetherSDR::TransmitModel::setVoxEnable);
            dispatch(&RadioModel :: requestProducerPttOff);
        '''})["producers"]
        self.assertEqual(row["calls"], ["requestProducerPttOff", "setVoxEnable"])

    def test_unrelated_member_pointers_and_method_definitions_are_quiet(self):
        rows = generate({"src/example.cpp": '''
            // &TransmitModel::setVoxEnable
            const char* doc = "&RadioModel::requestProducerPttOn";
            void TransmitModel::setVoxEnable(bool enabled) {}
            dispatch(&Other::setVoxEnable, &TransmitModel::setVoxEnableDelay);
        '''})["producers"]
        self.assertEqual(rows, [])

    def test_comments_literals_and_forwarded_inputs_are_quiet(self):
        rows = generate({"src/example.cpp": '''
            // model.registerTxProducer(this);
            const char* doc = R"doc(model.requestProducerPttOn(input))doc";
            void forward(const TxCoordinator::Request& input) { queue.append(input); }
            camera.capture(frame);
            guard.request();
        '''})["producers"]
        self.assertEqual(rows, [])


if __name__ == "__main__":
    unittest.main()
