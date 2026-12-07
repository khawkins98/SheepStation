# SPDX-License-Identifier: MIT
"""Validate canonical load evidence; exit zero alone is never evidence."""
import datetime,math,re,statistics
class Refused(ValueError):pass
def need(c,m):
 if not c:raise Refused(m)
def number(value):
 try:n=float(value)
 except (TypeError,ValueError):raise Refused('missing/malformed numeric load field')
 need(math.isfinite(n) and n>=0,'nonfinite/negative load');return n
def fields(line):
 pairs=[v.split('=',1) for v in line.split()[1:] if '=' in v]
 need(len({k for k,v in pairs})==len(pairs),'duplicate load field');return dict(pairs)
def samples(text,required=('pre','during','post')):
 rows=[]
 for line in text.splitlines():
  if not line.strip():continue
  need(line.startswith(('[LOADGATE-SAMPLE] ','[LOADGATE] verdict=','[LOADGATE] NOTE ')),'unknown/malformed canonical load record')
  if not line.startswith('[LOADGATE-SAMPLE] '):continue
  f=fields(line);need(set(f)=={'t','phase','load1','load5','load15','cpu_idle'},'sample schema')
  try:stamp=datetime.datetime.strptime(f['t'],'%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=datetime.timezone.utc).timestamp()
  except (KeyError,ValueError):raise Refused('sample timestamp missing/malformed')
  need(f['phase'] in ('pre','during','post'),'unexpected sample phase')
  row={**f,'epoch_second':stamp}
  for name in ('load1','load5','load15'):row[name]=number(f[name])
  row['cpu_idle_available']=f['cpu_idle']!='na'
  if row['cpu_idle_available']:need(number(f['cpu_idle'])<=100,'invalid CPU idle')
  rows.append(row)
 for phase in required:need(any(r['phase']==phase for r in rows),'no finite canonical '+phase+' samples')
 need(all(a['epoch_second']<=b['epoch_second'] for a,b in zip(rows,rows[1:])),'load timestamp ordering gap')
 need(all(b['epoch_second']-a['epoch_second']<=6 for a,b in zip(rows,rows[1:])),'canonical sample gap exceeds6s')
 return rows
def validate(text):
 rows=samples(text);reports=[fields(l) for l in text.splitlines() if l.startswith('[LOADGATE] verdict=')]
 need(len(reports)==1,'one final during report required');f=reports[0]
 need(f.get('phase')=='during' and f.get('verdict') in ('QUIET','INVADED'),'missing/UNMEASURED during report')
 metric=f.get('metric');need(metric in ('load1','load5','load15'),'unknown report metric')
 values=[r[metric] for r in rows if r['phase']=='during'];need(f.get('samples')==str(len(values)) and len(values)>0,'zero/mismatched during count')
 for key,expected in [('min',min(values)),('mean',statistics.mean(values)),('max',max(values)),('last',values[-1])]:need(abs(number(f.get(key))-expected)<=.011,'inconsistent during statistic '+key)
 threshold=number(f.get('threshold'));need(f['verdict']==('QUIET' if max(values)<=threshold else 'INVADED'),'inconsistent load verdict')
 return {'samples':rows,'during_report':f,'scope':'functional host context only; no evidence sample overlapped tiny fixed-work loop; high load does not void outcome','CPU_idle':'availability explicit; canonical optional side-record'}
