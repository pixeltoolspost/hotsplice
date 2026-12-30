# SPDX-License-Identifier: GPL-3.0-only
"""Controls for the managed approval boundary. Never open a native prompt."""
import json
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from managed_approval import ApprovalFailure, ManagedApproval as Helper
from workflow import Refusal, Workflow, digest, encode, identity, valid_picture_contract


class ManagedApproval(unittest.TestCase):
    def setUp(self):
        base = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.root = base / "media"
        self.root.mkdir()
        self.backend = Mock()
        self.backend.cli = Path(sys.executable)
        self.backend.approve.return_value = "receipt"
        self.backend.verify.side_effect = lambda statement, receipt: receipt == "receipt"
        self.enterContext(patch("workflow.discover_approval", return_value=self.backend, create=True))
        self.workflow = Workflow(self.root, sys.executable, base / "state")
        self.plan = "a" * 32
        def name(leaf):
            return str(self.root / leaf)

        for leaf in ("master.mov", "donor.mov"):
            (self.root / leaf).touch()
        edit = {"kind": "picture", "first": 2, "end": 5, "donor_first": 4,
                "first_timecode": "01:00:00:02", "last_timecode": "01:00:00:04"}
        plan = {"master": {"path": name("master.mov")}, "donor": {"path": name("donor.mov")},
                "first": 2, "end": 5, "donor_first": 4, "pcm_copy": "master", "edits": [edit]}
        body = encode({"master": name("master.mov"), "donor": name("donor.mov"), "destination": name("new.mov"),
                       "first": 2, "end": 5, "donor_first": 4, "channels": "retain_all_master",
                       "parent": identity(self.root), "full_decode": True, "native": {"plan_text": encode(plan), "result": plan},
                       "cli": str(self.workflow.cli), "cli_sha256": self.workflow.binary_digest()})
        with self.workflow.transaction() as db:
            db.execute("INSERT INTO plans(id,body,digest,state,created) VALUES (?, ?, ?, 'pending', ?)",
                       (self.plan, body, digest(body), time.time()))

    def test_known_dnx_depth_labels_are_accepted(self):
        def picture(depth, label):
            return {"sample_entry": "AVdh", "cid": 1271, "bit_depth": depth, "container_bit_depth": label}
        for depth, label in ((8, 12), (10, 12), (12, 10)):
            self.assertTrue(valid_picture_contract(picture(depth, label)))
        for depth, label in ((8, 10), (12, 8), (10, 8), (12, 12)):
            self.assertFalse(valid_picture_contract(picture(depth, label)))

    def test_tty_cannot_approve_in_managed_mode(self):
        with patch("sys.stdin.isatty", return_value=True), patch("sys.stdout.isatty", return_value=True), \
                patch("builtins.input", return_value=""):
            self.workflow.approve(self.plan)
        self.backend.approve.assert_called_once()

    def test_database_state_does_not_grant_managed_approval(self):
        with self.workflow.transaction() as db:
            db.execute("UPDATE plans SET state='approved' WHERE id=?", (self.plan,))
        with patch("workflow.subprocess.Popen"), self.assertRaises(Refusal) as error:
            self.workflow.submit("apply", self.plan)
        self.assertEqual(error.exception.code, "approval_required")

    def test_approved_plan_bytes_reach_the_media_worker_without_a_shared_plan_file(self):
        with patch("sys.stdin.isatty", return_value=True), patch("sys.stdout.isatty", return_value=True):
            self.workflow.approve(self.plan)
        with patch("workflow.subprocess.Popen"):
            job = self.workflow.submit("apply", self.plan)["job_id"]

        def native(args, watch, **options):
            self.assertEqual(args[0], "_apply-stdin")
            self.assertIn(b'"donor_first":4', options["input_data"])
            self.assertFalse(list(self.root.rglob("plan.json")))
            Path(args[-1]).write_bytes(b"verified candidate")
            return {"result": {"verified": True}}

        with patch.object(self.workflow, "native", side_effect=native):
            self.workflow.worker(job)
        self.assertEqual(self.workflow.status(job)["state"], "succeeded")
        self.assertEqual((self.root / "new.mov").read_bytes(), b"verified candidate")

    def test_receipt_from_another_plan_does_not_authorize_the_rewritten_plan(self):
        approved = {}

        def sign(statement):
            approved["statement"] = statement
            return "receipt"

        self.backend.approve.side_effect = sign
        self.backend.verify.side_effect = lambda statement, receipt: statement == approved["statement"]
        with patch("sys.stdin.isatty", return_value=True), patch("sys.stdout.isatty", return_value=True):
            self.workflow.approve(self.plan)
        with self.workflow.transaction() as db:
            row, _ = self.workflow.get_plan(db, self.plan)
            replacement = row["body"].replace("new.mov", "unapproved.mov")
            db.execute("UPDATE plans SET body=?, digest=? WHERE id=?", (replacement, digest(replacement), self.plan))
        with self.assertRaises(Refusal) as error:
            self.workflow.submit("apply", self.plan)
        self.assertEqual(error.exception.code, "approval_required")

    def test_unavailable_helper_does_not_open_typed_fallback(self):
        self.backend.approve.side_effect = ApprovalFailure("System approval unavailable.")
        with patch("sys.stdin.isatty", return_value=True), patch("sys.stdout.isatty", return_value=True), \
                patch("builtins.input") as typed, self.assertRaises(Refusal) as error:
            self.workflow.approve(self.plan)
        self.assertEqual(error.exception.code, "approval_unavailable")
        typed.assert_not_called()

    def test_fake_installation_supplies_enrollment_to_the_fixed_helper(self):
        helper = self.root / "test-helper"
        (self.root / "enrollment.txt").write_text("12ab\n", encoding="ascii")
        client = Helper(self.root, helper, Path(sys.executable))
        with patch("managed_approval.check_protected") as protection, patch("managed_approval.subprocess.run") as run:
            run.return_value.returncode = 0
            run.return_value.stdout = b"ok\n"
            self.assertTrue(client.verify("signed plan", "34ab"))
            protection.assert_called_once_with(self.root / "enrollment.txt")
            self.assertEqual(run.call_args.args[0], [helper, "verify"])
            self.assertEqual(json.loads(run.call_args.kwargs["input"]),
                             {"statement": "signed plan", "enrollment": "12ab", "receipt": "34ab"})
        with patch("managed_approval.check_protected", side_effect=ApprovalFailure("Unprotected.")):
            with self.assertRaises(ApprovalFailure):
                client.verify("signed plan", "34ab")

    def test_forged_job_is_rejected_before_media_work(self):
        job = "b" * 32
        with self.workflow.transaction() as db:
            db.execute("UPDATE plans SET state='used' WHERE id=?", (self.plan,))
            db.execute("INSERT INTO jobs(id,kind,plan,state,updated) VALUES (?, 'apply', ?, 'queued', ?)",
                       (job, self.plan, time.time()))
        with patch.object(self.workflow, "run_job") as execute:
            self.workflow.worker(job)
            execute.assert_not_called()
        self.assertEqual(self.workflow.status(job)["error"]["code"], "approval_required")


if __name__ == "__main__":
    unittest.main()
