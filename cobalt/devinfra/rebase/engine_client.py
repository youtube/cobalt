# Copyright 2026 The Cobalt Authors. All Rights Reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
"""In-process client for invoking CobaltReasoningEngine."""

import logging
import os
import sys
from typing import Any, Dict, Optional

from token_usage import TokenUsage

log = logging.getLogger(__name__)


# pylint: disable=too-many-arguments,too-many-positional-arguments,unused-argument
class ReasoningEngineClient:
  """Client that dispatches rebase tasks to an in-process engine."""

  def __init__(
      self,
      *,
      project_id: Optional[str] = None,
      location: str = "global",
      flash_model: str,
      expert_model: str,
      expert_location: Optional[str] = None,
      skills_dir: Optional[str] = None,
      **kwargs,
  ):
    self.project_id = (
        project_id or os.environ.get("GCP_PROJECT") or
        os.environ.get("GOOGLE_CLOUD_PROJECT"))
    self.location = location
    self.flash_model = flash_model
    if not flash_model or not expert_model:
      raise ValueError("flash_model and expert_model are required.")
    self.expert_model = expert_model
    self.expert_location = expert_location or os.environ.get("EXPERT_LOCATION")
    self.skills_dir = skills_dir
    # Token counts of every model call made through this client.
    self.token_usage = TokenUsage()
    self._local_engine: Any = None

  def _get_engine(self) -> Any:
    """Returns the in-process CobaltReasoningEngine instance."""
    if self._local_engine is not None:
      return self._local_engine
    try:
      from reasoning_engine.engine import CobaltReasoningEngine  # pylint: disable=import-outside-toplevel
    except ImportError:
      pkg_dir = os.path.dirname(os.path.abspath(__file__))
      if pkg_dir not in sys.path:
        sys.path.insert(0, pkg_dir)
      from reasoning_engine.engine import CobaltReasoningEngine  # pylint: disable=import-outside-toplevel

    log.info("  [REASONING_ENGINE_CLIENT] Initializing in-process engine...")
    self._local_engine = CobaltReasoningEngine(
        project_id=self.project_id,
        location=self.location,
        flash_model=self.flash_model,
        expert_model=self.expert_model,
        expert_location=self.expert_location,
        skills_dir=self.skills_dir,
    )
    return self._local_engine

  def query(self, action: str, **kwargs) -> Any:
    """Dispatches query to the in-process engine.

    Token usage reported by the engine is added to self.token_usage and
    removed from the returned result.
    """
    kwargs["flash_model"] = kwargs.get("flash_model") or self.flash_model
    kwargs["expert_model"] = kwargs.get("expert_model") or self.expert_model
    res = self._get_engine().query(action=action, **kwargs)
    if isinstance(res, dict):
      for call in res.pop("usage", None) or []:
        self.token_usage.add(call["prompt_tokens"], call["completion_tokens"],
                             call["total_tokens"], call["model"])
    return res

  def generate_expert_guidance(
      self,
      target: str = "",
      diagnostics: str = "",
      source_contexts: str = "",
      *,
      error_trace: str = "",
      file_context: str = "",
      target_file: str = "",
      trajectory_history: str = "",
      working_diff: str = "",
      investigation_history: str = "",
      raw_log: str = "",
      all_diagnostics: str = "",
      mode: str = "compiler",
      expert_model: Optional[str] = None,
  ) -> Dict[str, Any]:
    """Requests Tier-2 Senior Architect guidance via Reasoning Engine."""
    eff_target = target or target_file or "cobalt"
    eff_diag = diagnostics or error_trace
    eff_ctx = source_contexts or file_context
    return self.query(
        action="generate_expert_guidance",
        target=eff_target,
        diagnostics=eff_diag,
        source_contexts=eff_ctx,
        trajectory_history=trajectory_history,
        working_diff=working_diff,
        investigation_history=investigation_history,
        raw_log=raw_log,
        all_diagnostics=all_diagnostics,
        mode=mode,
        expert_model=expert_model,
    )

  # pylint: disable=unused-argument
  def resolve_conflict(
      self,
      file_path: str,
      language: str,
      raw_conflict: str,
      *,
      context_before: str = "",
      context_after: str = "",
      git_context: str = "",
      investigation_history: str = "",
      instruction: str = "",
      expert_guidance: str = "",
      use_expert: bool = False,
      **kwargs,
  ) -> Dict[str, Any]:
    """Resolves source/DEPS merge conflict via the in-process engine."""
    return self.query(
        action="resolve_conflict",
        file_path=file_path,
        language=language,
        raw_conflict=raw_conflict,
        context_before=context_before,
        context_after=context_after,
        git_context=git_context,
        investigation_history=investigation_history,
        instruction=instruction,
        expert_guidance=expert_guidance,
        use_expert=use_expert,
    )

  # pylint: disable=unused-argument
  def heal_gn_error(
      self,
      error_trace: str,
      file_context: str = "",
      *,
      attempt_history: str = "",
      investigation_history: str = "",
      expert_guidance: str = "",
      use_expert: bool = False,
      **kwargs,
  ) -> Dict[str, Any]:
    """Fixes GN build error via the in-process engine."""
    return self.query(
        action="heal_gn_error",
        error_trace=error_trace,
        file_context=file_context,
        attempt_history=attempt_history,
        investigation_history=investigation_history,
        expert_guidance=expert_guidance,
        use_expert=use_expert,
    )

  # pylint: disable=unused-argument
  def heal_compiler_error(
      self,
      target: str = "",
      diagnostics: str = "",
      source_contexts: str = "",
      *,
      error_trace: str = "",
      file_context: str = "",
      target_file: str = "",
      history: str = "",
      investigation_history: str = "",
      expert_guidance: str = "",
      use_expert: bool = False,
      **kwargs,
  ) -> Dict[str, Any]:
    """Fixes compiler / linker error via the in-process engine."""
    eff_target = target or target_file or "cobalt"
    eff_diag = diagnostics or error_trace
    eff_ctx = source_contexts or file_context

    return self.query(
        action="heal_compiler_error",
        target=eff_target,
        diagnostics=eff_diag,
        source_contexts=eff_ctx,
        history=history,
        investigation_history=investigation_history,
        expert_guidance=expert_guidance,
        use_expert=use_expert,
    )

  def judge_commit(
      self,
      *,
      phase: str,
      trigger: str,
      outcome: str,
      diff: str,
      rationales: str = "",
      decide: bool = True,
  ) -> Dict[str, Any]:
    """Asks for the commit message of one fix, and whether it is one.

    With decide=False only the message is asked for. Returns the engine's
    dict with a "judgement" JSON string; see fix_commits.parse_judgement.
    """
    return self.query(
        action="judge_commit",
        phase=phase,
        trigger=trigger,
        outcome=outcome,
        diff=diff,
        rationales=rationales,
        decide=decide,
    )
