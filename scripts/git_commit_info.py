"""Hands the build the git facts it stamps into the firmware."""

Import("env")
from git_utils import get_git_commit_count, get_git_commit_time, get_git_dirty, get_git_hash


def get_git_info():
    git_hash = get_git_hash()
    git_commit_count = get_git_commit_count()
    git_commit_time = get_git_commit_time()
    git_dirty = get_git_dirty()

    env['GIT_COMMIT_HASH'] = git_hash
    env['GIT_COMMIT_COUNT'] = git_commit_count
    env['GIT_COMMIT_TIME'] = git_commit_time
    env['GIT_DIRTY'] = git_dirty

    print("Git commit hash:", hex(env['GIT_COMMIT_HASH']))
    print("Git commit count:", env['GIT_COMMIT_COUNT'])
    print("Git commit time:", env['GIT_COMMIT_TIME'])
    print("Git dirty:", env['GIT_DIRTY'])

get_git_info()
