#!/usr/bin/env python3
"""Reads the GitHub Actions results of a commit of this repository: the state of its runs and jobs, and the annotations
the jobs left (.github/scripts/annotate_failures.py writes the failures there, readable without a job log).

    python3 Tools/CIStatus.py status <commit>          # one line per run and job, with failed steps (a hash or a branch)
    python3 Tools/CIStatus.py annotations <commit>        # the failure annotations of the jobs that did not succeed
    python3 Tools/CIStatus.py annotations <commit> --all  # every annotation of every check run (notices too)
    python3 Tools/CIStatus.py selftest

Informational jobs (c_InformationalJobs: the second GPU driver) tell something and decide nothing: their lines begin with
"informational job", never with "job", a failure of theirs leaves the run a success (continue-on-error in the workflow),
and status does not wait for them.

The repository is origin's (GitHub). The API allows 60 requests an hour without a token: the tool uses GH_TOKEN or
GITHUB_TOKEN, else `gh auth token` when the GitHub CLI is signed in, and never prints it.

Exit codes of status: 0 when every run completed (but for informational jobs), 3 while something still runs or no run
started yet, 2 on API or usage errors. annotations: 0, or 2 on errors. Only the standard library is used.
"""

import argparse
import contextlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import urllib.error
import urllib.request


# The names of .github/workflows/ci.yml's jobs that never decide whether a commit may land.
c_InformationalJobs = ('Second GPU driver',)


def job_label(job):
    return 'informational job' if job['name'] in c_InformationalJobs else 'job'


def find_repository():
    url = subprocess.run(['git', 'remote', 'get-url', 'origin'], capture_output=True, text=True,
                         cwd=os.path.dirname(os.path.abspath(__file__))).stdout.strip()
    match = re.search(r'github\.com[:/]([^/]+)/([^/]+?)(\.git)?$', url)
    if not match:
        raise RuntimeError("origin is not a GitHub repository: '%s'" % url)
    return 'https://api.github.com/repos/%s/%s' % (match.group(1), match.group(2))


def resolve_commit(revision):
    """The full hash of a revision (a short hash, a branch): the API knows commits by their full hashes only."""
    result = subprocess.run(['git', 'rev-parse', '--verify', '--quiet', revision + '^{commit}'], capture_output=True, text=True,
                            cwd=os.path.dirname(os.path.abspath(__file__)))
    sha = result.stdout.strip()
    if result.returncode != 0 or not re.fullmatch(r'[0-9a-f]{40}', sha):
        raise RuntimeError("'%s' does not name a commit of this repository (fetch it first?)" % revision)
    return sha


def find_token():
    for variable in ('GH_TOKEN', 'GITHUB_TOKEN'):
        if os.environ.get(variable):
            return os.environ[variable]
    if shutil.which('gh'):
        result = subprocess.run(['gh', 'auth', 'token'], capture_output=True, text=True)
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.strip()
    return None


class GitHub:
    def __init__(self):
        self.repository = find_repository()
        self.token = find_token()

    def get(self, url):
        if not url.startswith('https://'):
            url = self.repository + url
        headers = {'Accept': 'application/vnd.github+json', 'User-Agent': 'strata-ci-status'}
        if self.token:
            headers['Authorization'] = 'Bearer ' + self.token
        with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=30) as response:
            return json.load(response)


def status(github, sha):
    runs = github.get('/actions/runs?head_sha=' + sha).get('workflow_runs', [])
    if not runs:
        print('no runs yet')
        return 3
    pending = False
    for run in runs:
        print('run', run['id'], run['name'], run['status'], run.get('conclusion'), run['html_url'])
        jobs = github.get('/actions/runs/%d/jobs' % run['id']).get('jobs', [])
        # A run whose only unfinished jobs are informational has decided. (Without one unfinished, a run that is not
        # completed may still start jobs that wait for others.)
        unfinished = [job for job in jobs if job['status'] != 'completed']
        decided = bool(unfinished) and all(job['name'] in c_InformationalJobs for job in unfinished) and len(unfinished) < len(jobs)
        pending = pending or (run['status'] != 'completed' and not decided)
        for job in jobs:
            print('  ' + job_label(job), job['name'], job['status'], job.get('conclusion'))
            for step in job.get('steps', []):
                if step.get('conclusion') not in (None, 'success', 'skipped'):
                    print('    step', step['name'], step.get('conclusion'))
    return 3 if pending else 0


def annotations(github, sha, every, limit):
    if every:
        for run in github.get('/commits/%s/check-runs?per_page=100' % sha)['check_runs']:
            if run['output']['annotations_count'] == 0:
                continue
            for annotation in github.get(run['output']['annotations_url']):
                print('==', run['name'], annotation['annotation_level'], annotation.get('title'))
                print((annotation.get('message') or '')[:limit])
        return 0
    for run in github.get('/actions/runs?head_sha=' + sha).get('workflow_runs', []):
        for job in github.get('/actions/runs/%d/jobs' % run['id']).get('jobs', []):
            print('===', job_label(job), job['name'], job['status'], job.get('conclusion'))
            if job.get('conclusion') in ('success', None):
                continue
            for annotation in github.get('/check-runs/%d/annotations?per_page=100' % job['id']):
                if annotation.get('annotation_level') != 'failure':
                    continue
                print('--- %s:%s %s' % (annotation.get('path'), annotation.get('start_line'), annotation.get('title') or ''))
                print((annotation.get('message') or '')[:limit])
    return 0


class FakeGitHub:
    """Stands in for the API in the self-test: one run with the jobs given as (name, status, conclusion)."""

    def __init__(self, run_status, jobs):
        self.run = {'id': 1, 'name': 'CI', 'status': run_status, 'conclusion': None, 'html_url': 'https://example.com'}
        self.jobs = [{'id': index, 'name': name, 'status': status, 'conclusion': conclusion, 'steps': []}
                     for index, (name, status, conclusion) in enumerate(jobs)]

    def get(self, url):
        return {'jobs': self.jobs} if url.endswith('/jobs') else {'workflow_runs': [self.run]}


def selftest():
    second = c_InformationalJobs[0]
    done = ('Linux', 'completed', 'success')
    cases = [
        ('everything completed', 'completed', [done, (second, 'completed', 'failure')], 0),
        ('only the informational job runs', 'in_progress', [done, (second, 'in_progress', None)], 0),
        ('another job runs too', 'in_progress', [done, ('macOS', 'queued', None), (second, 'in_progress', None)], 3),
        ('no other job is known yet', 'queued', [(second, 'queued', None)], 3),
        ('a job may still follow', 'in_progress', [done], 3),
    ]
    failed = []
    for what, run_status, jobs, expected in cases:
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = status(FakeGitHub(run_status, jobs), 'sha')
        lines = [line.strip() for line in output.getvalue().splitlines()]
        if code != expected:
            failed.append('%s: exit code %d, not %d' % (what, code, expected))
        labels = ['informational job' if name == second else 'job' for name, _, _ in jobs]
        if [line.split(' ' + name)[0] for line, (name, _, _) in zip(lines[1:], jobs)] != labels:
            failed.append('%s: the jobs read as %s' % (what, lines[1:]))
    workflow = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), '.github', 'workflows', 'ci.yml')
    with open(workflow, encoding='utf-8') as file:
        text = file.read()
    for name in c_InformationalJobs:
        # The jobs are the keys two spaces in; without continue-on-error a failure of the job would fail the run.
        jobs = [job for job in re.split(r'^  (?=[\w-]+:$)', text, flags=re.MULTILINE) if '\n    name: %s\n' % name in job]
        if len(jobs) != 1:
            failed.append('ci.yml has %d jobs named "%s"' % (len(jobs), name))
        elif '\n    continue-on-error: true\n' not in jobs[0]:
            failed.append('the job "%s" of ci.yml is informational but has no continue-on-error: true' % name)
    for failure in failed:
        print('FAIL: %s' % failure)
    print('CIStatus self-test: %s' % ('passed' if not failed else '%d failures' % len(failed)))
    return 0 if not failed else 1


def main():
    parser = argparse.ArgumentParser(description='Reads the GitHub Actions results of a commit.')
    parser.add_argument('command', choices=['status', 'annotations', 'selftest'])
    parser.add_argument('sha', nargs='?', help='the commit (a hash, short or full, or a branch)')
    parser.add_argument('--all', action='store_true', help='annotations: every annotation of every check run')
    parser.add_argument('--limit', type=int, default=20000, help='annotations: characters per annotation (default 20000)')
    options = parser.parse_args()
    if options.command == 'selftest':
        return selftest()
    if not options.sha:
        parser.error('%s needs a commit' % options.command)
    try:
        sha = resolve_commit(options.sha)
        github = GitHub()
        if options.command == 'status':
            return status(github, sha)
        return annotations(github, sha, options.all, options.limit)
    except (urllib.error.URLError, RuntimeError, ValueError) as error:
        print('api error:', error)
        return 2


if __name__ == '__main__':
    sys.exit(main())
