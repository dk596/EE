<?php
date_default_timezone_set('America/Los_Angeles');
require_once 'db.php';

$events = $pdo->query('SELECT event_id, timestamp, duration_s, ATE_g, code FROM FeedingEvents ORDER BY timestamp ASC, event_id ASC')->fetchAll(PDO::FETCH_ASSOC);

$today = date('Y-m-d');
$weekStart = date('Y-m-d', strtotime('-6 days'));
$todayAte = $weekAte = 0.0;
$todayDur = $weekDur = 0;
$labels = $ateData = $durData = [];

foreach ($events as $r) {
    if ((int)$r['code'] !== 1) continue;
    $ts = strtotime($r['timestamp']);
    $day = date('Y-m-d', $ts);
    $ate = (float)$r['ATE_g'];
    $dur = max(0, (int)$r['duration_s']);

    if ($day === $today) { $todayAte += $ate; $todayDur += $dur; }
    if ($day >= $weekStart && $day <= $today) { $weekAte += $ate; $weekDur += $dur; }

    $labels[] = date('M j, H:i:s', $ts);
    $ateData[] = $ate;
    $durData[] = (int)$r['duration_s'];
}

$stats = [
    'Total Consumption Today'      => number_format($todayAte, 1) . ' g',
    'Consumption Speed Today'      => number_format($todayDur ? $todayAte / $todayDur : 0, 2) . ' g/sec',
    'Avg Daily Consumption (7d)'   => number_format($weekAte / 7, 1) . ' g/day',
    'Avg Consumption Speed (7d)'   => number_format($weekDur ? $weekAte / $weekDur : 0, 2) . ' g/sec',
];
?>
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <title>Smart Pet Feeder Telemetry</title>
    <style>
        table { border-collapse: collapse; margin-bottom: 20px; }
        th, td { border: 1px solid #999; padding: 6px; }
        .chart { width: 720px; margin-bottom: 24px; }
        #aiBox { display: none; max-width: 720px; margin: 12px 0; padding: 10px; border: 1px solid #ccc; white-space: pre-wrap; }
    </style>
</head>
<body>
    <h2>Smart Pet Feeder Dashboard</h2>
    <button onclick="location.reload()">Refresh</button>
    <button id="analyzeBtn" onclick="analyze()">Analyze</button>
    <div id="aiBox"></div>

    <h3>Statistics</h3>
    <table>
        <tr><th>Statistic</th><th>Value</th></tr>
        <?php foreach ($stats as $k => $v): ?>
            <tr><td><?= $k ?></td><td><?= htmlspecialchars($v) ?></td></tr>
        <?php endforeach; ?>
    </table>

    <h3>Feeding Graphs (ATE Only)</h3>
    <?php if ($labels): ?>
        <div class="chart"><canvas id="cAte"></canvas></div>
        <div class="chart"><canvas id="cDur"></canvas></div>
        <script src="https://cdnjs.cloudflare.com/ajax/libs/Chart.js/3.7.1/chart.min.js"></script>
        <script>
            const labels = <?= json_encode($labels) ?>;
            const makeChart = (id, label, data, yText, color) => new Chart(document.getElementById(id), {
                type: 'bar',
                data: { labels, datasets: [{ label, data, backgroundColor: color }] },
                options: { scales: { y: { beginAtZero: true, title: { display: true, text: yText } } } }
            });
            makeChart('cAte', 'Food Consumed (g)', <?= json_encode($ateData) ?>, 'ATE (g)', 'rgba(54,162,235,0.7)');
            makeChart('cDur', 'Feeding Duration (s)', <?= json_encode($durData) ?>, 'Duration (s)', 'rgba(255,159,64,0.7)');
        </script>
    <?php else: ?>
        <p>No ATE (+1) events recorded yet.</p>
    <?php endif; ?>

    <h3>Event Log</h3>
    <table>
        <tr><th>ID</th><th>Timestamp</th><th>Type</th><th>Duration (s)</th><th>Amount (g)</th><th>Code</th></tr>
        <?php foreach (array_reverse($events) as $e): ?>
            <tr>
                <td><?= htmlspecialchars((string)$e['event_id']) ?></td>
                <td><?= htmlspecialchars($e['timestamp']) ?></td>
                <td><?= (int)$e['code'] === -1 ? 'REFILL' : 'ATE' ?></td>
                <td><?= htmlspecialchars((string)$e['duration_s']) ?></td>
                <td><?= htmlspecialchars((string)$e['ATE_g']) ?></td>
                <td><?= htmlspecialchars((string)$e['code']) ?></td>
            </tr>
        <?php endforeach; ?>
    </table>

    <script>
        async function analyze() {
            const btn = document.getElementById('analyzeBtn'), box = document.getElementById('aiBox');
            btn.disabled = true; btn.textContent = 'Analyzing...';
            box.style.display = 'block'; box.textContent = 'Analyzing...';
            try {
                const d = await (await fetch('analyze_feeding.php', { method: 'POST' })).json();
                box.textContent = (d.ok && d.analysis) ? d.analysis : (d.error || 'Analysis unavailable.');
            } catch {
                box.textContent = 'Analysis unavailable.';
            } finally {
                btn.disabled = false; btn.textContent = 'Analyze';
            }
        }
    </script>
</body>
</html>
