function [T, meta, runId] = runclass(repo, host, outCsv, varargin)
%RUNCLASS  Run one measurement class on the board and fetch the rows.
%
%   T = RUNCLASS(repo, host, outCsv, 'field', value, ...)
%
%   [T, meta, runId] = RUNCLASS('.', 'curvetracer.local', 'fam.csv', ...
%       'mclass', 0, 'vbe', [0.60 0.62 0.64], 'vce_min', 0, ...
%       'vce_max', 8, 'n_vce', 17, 'ilim_c', 0.020, ...
%       'ilim_b', 0.002, 'p_max_w', 0.300);
%
%   T       the rows as a table; the CSV is also written to outCsv
%   meta    the run's meta.json: the plan AS ACCEPTED, plus the
%           calibration snapshot the rows were derived with
%   runId   the board's id for the run, which outlives this call
%
% THE MIRROR OF tools/runclass.py, AND MEANT TO STAY ONE. Same
% arguments, same order of operations, same output file. If you change
% what one of them sends, change the other. The difference is only what
% each language is for: the Python prints and exits, this hands back a
% table.
%
% Name/value pairs rather than the Python's k=v strings, because that
% is what a MATLAB caller expects - but they are the same fields in the
% same spelling and they reach the board untouched. Numbers format with
% %.10g, which carries a float well past the 0.685 mV the source can
% actually resolve.
%
% THE RUN BELONGS TO THE BOARD, NOT TO THIS FUNCTION. /api/sweep
% returns a run_id and the rows land in flash as they are measured, so
% a Ctrl-C here loses nothing: the sweep continues and the web page or
% a later call will find it. That is why this polls rather than holding
% anything open.
%
% THE TOKEN GOES IN THE BODY, NOT THE QUERY STRING, for the reason
% web/app.js gives: a query string reaches server logs, shell history
% and the Referer header of whatever loads next. It is derived here,
% used once, and never printed or returned.
%
% Needs webread/webwrite (R2014b or later) and the JVM, which supplies
% the HMAC. No toolboxes.
%
% WRAPPED AT 75 COLUMNS, not the 79 the C and Python here use: that is
% where the MATLAB editor draws its line. Do not reflow it to match the
% rest of the repository.

  POLL_S    = 3.0;    % floor; the board's own poll_ms raises it
  TIMEOUT_S = 1800.0;

  if nargin < 3 || mod(numel(varargin), 2) ~= 0
    error('runclass:usage', ...
          'usage: runclass(repo, host, outCsv, ''field'', value, ...)');
  end

  plan = struct();
  for k = 1:2:numel(varargin)
    name = varargin{k};
    if ~(ischar(name) || isstring(name))
      error('runclass:usage', 'plan field names must be text');
    end
    plan.(char(name)) = valueToText(varargin{k + 1});
  end

  tok = apiToken(repo, host);

  % ---- start ----------------------------------------------------------
  % A refused plan comes back 4xx with {"gate":...,"why":...}, and that
  % is surfaced whole rather than as "HTTP 422": the gate names itself
  % and the why says which number broke it.
  fields = [fieldnames(plan).'; struct2cell(plan).'];
  try
    d = httpPostForm(host, '/api/sweep', ...
                     [fields(:).', {'token', tok}]);
  catch err
    error('runclass:refused', 'start refused - %s', err.message);
  end

  if ~isfield(d, 'run_id')
    error('runclass:norunid', 'no run_id in the reply');
  end
  runId = d.run_id;
  fprintf('start: run %d, %d point(s), est %g s\n', runId, ...
          getfielddef(d, 'points', 0), getfielddef(d, 'est_s', 0));

  % ---- wait -----------------------------------------------------------
  % The cadence comes from the server rather than being chosen here. It
  % knows what a point costs on this plan, and polling faster would only
  % add HTTP work to the loop doing the measuring.
  poll = max(POLL_S, getfielddef(d, 'poll_ms', 0) / 1000);

  t0   = tic;
  last = [-1 -1 -1];
  while true
    pause(poll);
    s   = httpGetJson(host, '/api/status');
    sw  = s.sweep;
    cur = [sw.done, sw.total, sw.phase];
    if any(cur ~= last)
      fprintf('  %5.0fs  run %d  %d/%d  phase %d  %s\n', toc(t0), ...
              sw.run_id, sw.done, sw.total, sw.phase, ...
              getfielddef(sw, 'verdict', ''));
      last = cur;
    end
    if ~sw.running
      break
    end
    if toc(t0) > TIMEOUT_S
      error('runclass:timeout', ...
            'timed out; the run is still on the board as %d', runId);
    end
  end

  % ---- collect --------------------------------------------------------
  meta = httpGetJson(host, sprintf('/api/run/meta?id=%d', runId));

  % fmt=csv IS NOT OPTIONAL. /api/run defaults to JSON, and the Python
  % mirror spent a while writing one line of JSON into a file named
  % .csv because it left this off.
  csv = webread(sprintf('http://%s/api/run?id=%d&fmt=csv', ...
                        host, runId), ...
                weboptions('Timeout', 60, 'ContentType', 'text'));

  fid = fopen(outCsv, 'w');
  if fid < 0
    error('runclass:write', 'cannot write %s', outCsv);
  end
  cleanup = onCleanup(@() fclose(fid));
  fwrite(fid, csv);
  clear cleanup

  T = readtable(outCsv);
  fprintf('\nwrote %s, %d row(s), verdict %s\n', outCsv, height(T), ...
          getfielddef(meta, 'verdict', '(none)'));
end

% -----------------------------------------------------------------------

function tok = apiToken(repo, host)
%APITOKEN  Derive this board's API token. Never printed or returned.
%
% The same derivation as tools/mkapitoken.py and tools/runclass.py:
% HMAC-SHA256 over the board's own MAC, keyed with tools/.apiseed,
% base64url, first 24 characters. The MAC is read FROM THE BOARD rather
% than written down here, so this file says nothing about which board
% it talks to.
  w = webread(sprintf('http://%s/api/wifi', host), ...
              weboptions('Timeout', 8, 'ContentType', 'text'));
  m = regexp(w, '([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}', ...
             'match', 'once');
  if isempty(m)
    error('runclass:nomac', ...
          'no MAC in /api/wifi; cannot derive the token');
  end
  macBytes = uint8(hex2dec(strsplit(m, ':')));

  seedPath = fullfile(repo, 'tools', '.apiseed');
  fid = fopen(seedPath, 'r');
  if fid < 0
    error('runclass:noseed', 'cannot read %s', seedPath);
  end
  seed = uint8(fread(fid, inf, '*uint8')).';
  fclose(fid);
  seed = seed(~ismember(seed, uint8([32 9 10 13])));  % .strip()

  % Java's byte is signed, so every array crossing the boundary is
  % RETYPED rather than cast - uint8 237 and int8 -19 are the same byte
  % and a cast would saturate instead of reinterpreting.
  macJ = javax.crypto.Mac.getInstance('HmacSHA256');
  macJ.init(javax.crypto.spec.SecretKeySpec( ...
      typecast(seed, 'int8'), 'HmacSHA256'));
  digest = macJ.doFinal(typecast(macBytes(:).', 'int8'));
  b64 = char(java.util.Base64.getUrlEncoder().encodeToString(digest));
  tok = b64(1:24);
end

function out = httpGetJson(host, path)
  out = webread(sprintf('http://%s%s', host, path), ...
                weboptions('Timeout', 20, 'ContentType', 'json'));
end

function [out, code] = httpPostForm(host, path, nv)
%HTTPPOSTFORM  POST name/value pairs as a form body, decode the reply.
%
% matlab.net.http RATHER THAN webwrite, FOR ONE REASON: webwrite throws
% on a 4xx and discards the response body, so a refused plan arrived as
%
%     The server returned the status 422 with message ""
%
% when the board had in fact said which gate refused it and which value
% broke it. The whole design of those replies is that a refusal names
% itself, and the convenience wrapper dropped the only part worth
% reading. This sends raw bytes and reads whatever comes back, at any
% status.
  parts = cell(1, numel(nv) / 2);
  for k = 1:2:numel(nv)
    parts{(k + 1) / 2} = sprintf('%s=%s', urlencode(nv{k}), ...
                                 urlencode(nv{k + 1}));
  end

  req = matlab.net.http.RequestMessage('POST', ...
      matlab.net.http.field.ContentTypeField( ...
          'application/x-www-form-urlencoded'));
  req.Body = matlab.net.http.MessageBody();
  req.Body.Payload = uint8(strjoin(parts, '&'));

  resp = req.send( ...
      matlab.net.URI(sprintf('http://%s%s', host, path)), ...
      matlab.net.http.HTTPOptions('ConnectTimeout', 30));

  code = double(resp.StatusCode);
  out  = decodeBody(resp.Body);

  if code >= 400
    % A FIXED IDENTIFIER. It was 'runclass:http%d', which is not legal
    % as one because of the %, so MATLAB silently took it as the FORMAT
    % string and ran it once per character of the arguments - the
    % board's refusal came back shredded into a hundred copies of the
    % identifier. The status belongs in the message, where it can be
    % formatted.
    error('runclass:httpError', 'HTTP %d: %s', code, bodyText(out));
  end
end

function out = decodeBody(body)
%DECODEBODY  Whatever came back, as a struct if it was JSON.
  d = body.Data;
  if isstruct(d)
    out = d;                   % already converted by the content type
  elseif ischar(d) || isstring(d)
    try
      out = jsondecode(char(d));
    catch
      out = char(d);           % not JSON; hand back the text
    end
  elseif isa(d, 'uint8')
    try
      out = jsondecode(char(d(:).'));
    catch
      out = char(d(:).');
    end
  else
    out = d;
  end
end

function txt = bodyText(out)
%BODYTEXT  A refusal as one line, in the board's own wording.
  if isstruct(out)
    bits = {};
    for f = {'gate', 'why', 'err', 'note'}
      if isfield(out, f{1}) && ~isempty(out.(f{1}))
        bits{end + 1} = sprintf('%s=%s', ...
            f{1}, toText(out.(f{1}))); %#ok<AGROW>
      end
    end
    if isempty(bits)
      txt = jsonencode(out);
    else
      txt = strjoin(bits, '  ');
    end
  else
    txt = toText(out);
  end
end

function s = toText(v)
  if ischar(v)
    s = v;
  elseif isstring(v)
    s = char(v);
  elseif isnumeric(v) && isscalar(v)
    s = sprintf('%g', v);
  else
    s = jsonencode(v);
  end
end

function s = valueToText(v)
  if ischar(v)
    s = v;
  elseif isstring(v)
    s = char(v);
  elseif islogical(v)
    s = sprintf('%d', double(v));
  elseif isnumeric(v) && isscalar(v)
    s = sprintf('%.10g', v);
  elseif isnumeric(v)
    % A list field such as `vbe` crosses as comma-separated text, which
    % is what the board parses. Accepting a MATLAB vector here lets a
    % caller write [0.60 0.62 0.64] and get the same plan as the
    % Python's vbe=0.60,0.62,0.64.
    s = strjoin(arrayfun(@(x) sprintf('%.10g', x), v(:).', ...
                         'UniformOutput', false), ',');
  else
    error('runclass:badvalue', ...
          'plan values must be text or numeric');
  end
end

function v = getfielddef(s, name, dflt)
  if isstruct(s) && isfield(s, name) && ~isempty(s.(name))
    v = s.(name);
  else
    v = dflt;
  end
end
