import criweb
from fastapi import Depends, HTTPException
from fastapi.responses import StreamingResponse

# router, get_db, get_api and _download_cdn_asset come from your project.

usm_key: int | None = None  # recovered from the first encrypted video, then reused


@router.get("/folder/{folder}/video/{asset_path:path}")
def folder_video(folder: str, asset_path: str,
                 db: Session = Depends(get_db), fgo: FGOApi = Depends(get_api)):
    global usm_key
    _, path, asset_name, cdn_name, content = _download_cdn_asset(folder, asset_path, db, fgo)
    try:
        video = criweb.remux(content, key=usm_key)
    except criweb.UsmError as exc:
        raise HTTPException(422, str(exc))
    usm_key = video.key or usm_key

    stem = cdn_name.rsplit(".", 1)[0]
    headers = {"Content-Disposition": f'inline; filename="{stem}.mp4"'}
    return StreamingResponse(video, media_type="video/mp4", headers=headers)
