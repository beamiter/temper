# Temper notebook

Run the cells separately. Review the working directory above the notebook before starting.

```bash
printf 'Welcome to Temper!\n'
pwd
```

## Exit status and separate error messages

This cell intentionally returns a failure.

```sh
printf 'Standard output\n'
printf 'Example error message\n' >&2
exit 1
```
