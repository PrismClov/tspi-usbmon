#!/usr/bin/env python3
"""Render the Tianma landscape boot clip. Requires numpy, OpenCV and FFmpeg."""
# SPDX-License-Identifier: MIT
import argparse
import math
from pathlib import Path
import shutil
import subprocess
import tempfile

import cv2
import numpy as np


W, H, FPS, FRAMES = 2160, 1080, 30, 90
CX, CY = 1074, 520


def ease(value):
    x = np.clip(value, 0.0, 1.0)
    return x * x * (3 - 2 * x)


def curve(a, b, c, d, samples=48):
    t = np.linspace(0, 1, samples)[:, None]
    a, b, c, d = map(np.asarray, (a, b, c, d))
    return (1-t)**3*a + 3*(1-t)**2*t*b + 3*(1-t)*t*t*c + t**3*d


def line(image, points, color, width=1):
    cv2.polylines(image, [np.int32(np.rint(points * 16))], False, color, width, cv2.LINE_AA, 4)


def background():
    y, x = np.mgrid[:H, :W].astype(np.float32)
    halo = np.exp(-((x-1000)/650)**2 - ((y-445)/400)**2)
    light = np.exp(-((x-450)/880)**2 - ((y+180)/560)**2)
    rng = np.random.default_rng(3566)
    grain = rng.normal(0, 0.85, (H,W)).astype(np.float32)
    planes = [base + h*halo + l*light + grain for base,h,l in ((6,12,5),(18,27,8),(18,16,5))]
    return np.uint8(np.clip(np.stack(planes,axis=2),0,255))


def leaf(seed):
    # A wood-sorrel leaflet has two rounded lobes and a notch on its outer edge.
    origin = np.array([166, 305])
    shape = np.vstack([
        curve((0,0),(-24,-34),(-132,-103),(-132,-183)),
        curve((-132,-183),(-133,-244),(-108,-277),(-67,-275)),
        curve((-67,-275),(-31,-276),(-12,-247),(-2,-222)),
        curve((-2,-222),(13,-253),(35,-279),(72,-273)),
        curve((72,-273),(128,-267),(145,-220),(131,-172)),
        curve((131,-172),(110,-97),(34,-35),(0,0))
    ]) + origin
    size = (326, 334)
    mask = np.zeros(size,np.uint8)
    cv2.fillPoly(mask,[np.int32(np.rint(shape*16))],255,cv2.LINE_AA,4)
    y,x = np.mgrid[:size[0],:size[1]].astype(np.float32)
    x -= origin[0]
    height = (origin[1]-y)/275
    half = np.tanh(x/8)
    rng = np.random.default_rng(seed)
    grain = cv2.GaussianBlur(rng.normal(0,1.0,size).astype(np.float32),(0,0),1.2)
    tone = .07+.47*height+.15*(1-np.abs(x)/145)-.10*half+.10*np.cos(x/47+height*5)+.016*grain
    # The pale crescent and pinnate veins are part of the leaf, so they fold with it.
    band_at = .68 + .12*(1-np.abs(x)/132) - .045*(x/125)**2
    band = np.exp(-((height-band_at)/.050)**2) * (.20+.80*ease(np.abs(x)/38))
    edge = cv2.distanceTransform(mask,cv2.DIST_L2,3)
    rim = np.exp(-edge/2.2)
    shade = np.array([6,56,42])
    sun = np.array([109+seed%8,184,101])
    rgb = shade+(sun-shade)*tone[:,:,None]+band[:,:,None]*[40,37,18]+rim[:,:,None]*[29,31,11]
    rgb += rng.normal(0,1.6,size)[:,:,None]
    rgb = np.uint8(np.clip(rgb,0,255))
    veins = rgb.copy()
    mid = curve((0,-2),(-6,-71),(6,-155),(-2,-218))+origin
    line(veins,mid,(167,201,131),2)
    for h, reach in ((38,62),(66,83),(93,94),(119,94),(147,83),(170,62)):
        for sign in (-1,1):
            v=curve((0,-h),(sign*14,-h-6),(sign*(reach*.76),-h-24),(sign*reach,-h-54))
            line(veins,v+origin,(150,193,124))
    rgb=cv2.addWeighted(rgb,.69,veins,.31,0)
    alpha=mask.astype(np.float32)/255
    premul=np.uint8(np.rint(rgb*alpha[:,:,None]))
    return np.dstack((premul,mask)),origin


def composite(frame, sprite, origin, angle, scale_x, scale_y):
    a=math.radians(angle)
    a11,a12=math.cos(a)*scale_x,-math.sin(a)*scale_y
    a21,a22=math.sin(a)*scale_x,math.cos(a)*scale_y
    matrix=np.array([[a11,a12,CX-a11*origin[0]-a12*origin[1]],
                     [a21,a22,CY-a21*origin[0]-a22*origin[1]]])
    corners=np.array([[0,0,1],[sprite.shape[1],0,1],[0,sprite.shape[0],1],[sprite.shape[1],sprite.shape[0],1]])@matrix.T
    x0,y0=np.floor(corners.min(axis=0)-2).astype(int)
    x1,y1=np.ceil(corners.max(axis=0)+2).astype(int)
    matrix[:,2]-=[x0,y0]
    w=cv2.warpAffine(sprite,matrix,(x1-x0,y1-y0),flags=cv2.INTER_LINEAR)
    target=frame[y0:y1,x0:x1]
    target[:]=w[:,:,:3]+((target.astype(np.uint16)*(255-w[:,:,3:])+127)//255).astype(np.uint8)


def render(target, ffmpeg):
    bg=background()
    leaves=[leaf(seed) for seed in (4,9,16,23)]
    stem=curve((CX,CY),(1030,637),(1126,748),(1122,817),110)
    rng=np.random.default_rng(41)
    pollen=[(rng.uniform(630,1515),rng.uniform(238,809),rng.uniform(0,6.3),rng.uniform(.5,1.7)) for _ in range(22)]
    command=[ffmpeg,"-hide_banner","-loglevel","error","-y","-f","rawvideo","-pix_fmt","rgb24",
             "-s",f"{W}x{H}","-r",str(FPS),"-i","pipe:0","-an","-c:v","libx264","-preset","medium",
             "-crf","17","-g","30","-bf","0","-profile:v","high","-pix_fmt","yuv420p",
             "-vf","scale=out_color_matrix=bt709","-colorspace","bt709","-color_primaries","bt709",
             "-color_trc","bt709","-movflags","+faststart",str(target)]
    with subprocess.Popen(command,stdin=subprocess.PIPE) as encoder:
        try:
            for i in range(FRAMES):
                t=i/FPS
                frame=bg.copy()
                progress=ease((t+.06)/.78)
                count=max(2,int(progress*len(stem)))
                for j in range(1,count):
                    h=1-j/len(stem)
                    line(frame,stem[j-1:j+1],(int(33+52*h),int(61+56*h),int(45+29*h)),max(2,round(3+7*h)))
                if count>3:
                    line(frame,stem[:count]+[-1.1,0],(109,141,90),1)
                for j,(angle,overall,delay) in enumerate(((-48,1.03,.23),(42,1.00,.40),(132,.88,.61),(222,.93,.79))):
                    q=float(ease((t-delay)/.95))
                    if q<=0: continue
                    bloom=1-(1-q)**2
                    settle=math.sin(math.pi*q)*.085
                    sx=overall*(.04+.96*q+settle)
                    sy=overall*(.12+.88*bloom)
                    composite(frame,*leaves[j],angle-13*(1-bloom),sx,sy)
                glow=float(ease((t+.015)/.55))
                if glow:
                    cv2.circle(frame,(CX,CY),max(1,round(5*glow)),(145,164,87),-1,cv2.LINE_AA)
                    if glow>.5:
                        cv2.circle(frame,(CX-1,CY-1),2,(210,210,143),-1,cv2.LINE_AA)
                for x,y,phase,radius in pollen:
                    light=glow*(.35+.65*(.5+.5*math.sin(phase+t*1.4))**2)
                    px=x+6*math.sin(phase+t*.45)
                    py=y-6*t
                    color=(int(18+71*light),int(39+53*light),int(31+23*light))
                    cv2.circle(frame,(round(px*16),round(py*16)),round(radius*16),color,-1,cv2.LINE_AA,4)
                encoder.stdin.write(frame.tobytes())
        finally:
            encoder.stdin.close()
        if encoder.wait():
            raise SystemExit("FFmpeg failed to encode the boot clip")


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output",nargs="?",type=Path,default=Path(__file__).resolve().parents[1]/"assets/boot-clover.h264")
    parser.add_argument("--ffmpeg",default="ffmpeg")
    parser.add_argument("--preview",type=Path,help="also save a landscape MP4 for desktop playback")
    args=parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        movie=Path(temp)/"clover.mp4"
        render(movie,args.ffmpeg)
        subprocess.run([args.ffmpeg,"-hide_banner","-loglevel","error","-y",
                        "-i",str(movie),"-map","0:v:0","-c:v","copy","-bsf:v",
                        "h264_mp4toannexb,h264_metadata=aud=insert","-f","h264",str(args.output)],check=True)
        if args.preview:
            shutil.copyfile(movie,args.preview)
