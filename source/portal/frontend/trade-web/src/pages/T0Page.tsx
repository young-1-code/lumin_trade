import { useState } from 'react';
import { useMutation, useQueryClient } from '@tanstack/react-query';
import { message } from 'antd';
import { api } from '../api';
import { ApiError } from '../api/client';
import { useT0Instances } from '../api/hooks';
import T0Drawer from '../features/t0/T0Drawer';
import T0Grid from '../features/t0/T0Grid';
import { describeError } from '../shared/errors';
import type { T0Action, T0Instance } from '../shared/types';

export default function T0Page() {
  const queryClient = useQueryClient();
  const { data: instances = [] } = useT0Instances();
  const [detailId, setDetailId] = useState<string | null>(null);

  const actionMutation = useMutation({
    mutationFn: ({ instanceId, action }: { instanceId: string; action: T0Action }) =>
      api.instanceAction(instanceId, action),
    onSuccess: () => {
      void queryClient.invalidateQueries({ queryKey: ['t0'] });
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '操作失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const openDetail = (instance: T0Instance) => setDetailId(instance.instanceId);

  return (
    <div className="page t0-page">
      <div className="page-heading compact-page-heading">
        <div>
          <div className="page-eyebrow">日内回转 / INTRADAY</div>
          <h1>T0 交易</h1>
          <p>监控策略实例、敞口和强平截止时间。</p>
        </div>
        <div className="page-heading-note">风险可控</div>
      </div>
      <div className="grid-toolbar">
        <span className="muted">共 {instances.length} 个 T0 实例</span>
        <span className="muted">强平截止 14:50</span>
      </div>
      <T0Grid instances={instances} onRowClick={openDetail} />

      <T0Drawer
        instanceId={detailId}
        busy={actionMutation.isPending}
        onClose={() => setDetailId(null)}
        onAction={(instanceId, action) => actionMutation.mutate({ instanceId, action })}
      />
    </div>
  );
}
