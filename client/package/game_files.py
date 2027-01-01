"""Write the list of game files the launcher checks, from a clean game folder.

    python client/package/game_files.py "D:/clean dump/XDefiant"
"""
import pathlib
import sys

OUTPUT = pathlib.Path(__file__).resolve().parents[1] / 'launcher' / 'game-files.txt'
FOLDERS = ('hunter/sdf', 'hunter/sdf_streaming')


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    game = pathlib.Path(sys.argv[1])
    if not (game / 'XDefiant.exe').is_file():
        sys.exit(f'{game} is not a game folder.')
    files = sorted(path for folder in FOLDERS for path in (game / folder).rglob('*') if path.is_file())
    OUTPUT.write_text(''.join(f'{path.stat().st_size} {path.relative_to(game).as_posix()}\n' for path in files),
                      encoding='utf-8', newline='\n')
    print(f'{len(files)} files written to {OUTPUT}')


if __name__ == '__main__':
    main()
